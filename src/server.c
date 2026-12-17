/* server.c - ./server <port>   (journal ./jobs.log, output ./out/<id>.out)
 * Main thread accepts; one thread per connection. First line "HELLO <K>"
 * means a worker (stays open), anything else is one client request.
 * table_lock guards the job table and workers[].
 */
#include "proto.h"
#include "jobtable.h"
#include "recovery.h"
#include "policy.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define JOURNAL_PATH        "jobs.log"
#define OUT_DIR             "out"
#define MAX_WORKERS         64
#define CANCEL_WAIT_SECONDS 3
#define FIRST_LINE_TIMEOUT  30

typedef struct {
    int in_use;     /* a connection thread owns this slot */
    int alive;      /* may be given jobs */
    int num;
    int fd;
    int k;
    int busy;
    int sending;    /* one writer; pins fd and slot until send returns */
    int paused;     /* BUSY: wait for another job to finish before retrying */
} Worker;

static Worker workers[MAX_WORKERS];
static int    worker_seq;
static int    sig_pipe[2] = { -1, -1 };

static void out_path(const Job *j, char *buf, size_t size)
{
    char id[32];

    snprintf(buf, size, OUT_DIR "/%s.out", job_id(j, id, sizeof id));
}

/* A disk error leaves the last journaled state authoritative. Do not issue
 * any more replies from a table that could disagree with the next replay. */
static void persistence_failure(void)
{
    fprintf(stderr, "server: storage error, stopping for recovery\n");
    _exit(EXIT_FAILURE);
}

/* Check close too: some filesystems defer reporting I/O errors until then. */
static int sync_and_close(int fd)
{
    if (fsync(fd) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return close(fd);
}

/* Publish a complete file (even for empty output) before the final record.
 * A crash before that record leaves the job eligible for replay. */
static int save_output(const Job *j, const char *data, size_t len)
{
    char path[64], tmp[] = OUT_DIR "/.result.XXXXXX";
    int fd, saved;

    out_path(j, path, sizeof path);
    fd = mkstemp(tmp);
    if (fd < 0)
        return -1;
    if (write_all(fd, data, len) != 0) {
        saved = errno;
        close(fd);
    } else if (sync_and_close(fd) != 0 || rename(tmp, path) != 0) {
        saved = errno;
    } else {
        fd = open(OUT_DIR, O_RDONLY | O_DIRECTORY);
        return fd < 0 ? -1 : sync_and_close(fd);
    }
    unlink(tmp);
    errno = saved;
    return -1;
}

static void finish_job(Job *j, jstate st, int code, const char *data, size_t len)
{
    char id[32], text[64];

    if (save_output(j, data, len) != 0) {
        fprintf(stderr, "server: cannot save output for %s: %s\n",
                job_id(j, id, sizeof id), strerror(errno));
        persistence_failure();
    }
    if (record_state(j, st, code) != 0) {
        fprintf(stderr, "server: journal write failed for %s\n",
                job_id(j, id, sizeof id));
        persistence_failure();
    }
    printf("server: job %s finished: %s\n", job_id(j, id, sizeof id),
           state_text(st, code, text, sizeof text));
}

static Worker *freest_worker(void)
{
    Worker *best = NULL;
    int i;

    for (i = 0; i < MAX_WORKERS; i++) {
        Worker *w = &workers[i];
        if (!w->alive || w->sending || w->paused || w->busy >= w->k)
            continue;
        if (best == NULL || w->k - w->busy > best->k - best->busy)
            best = w;
    }
    return best;
}

/* Enter and leave with table_lock held. Only this writer can use the
 * socket until it clears sending. A lost worker waits for the writer
 * before releasing the slot. Job ids and commands are immutable. */
static void send_worker(Worker *w, const Job *j, int cancel)
{
    char id[32];
    int fd = w->fd, rc;

    job_id(j, id, sizeof id);
    w->sending = 1;
    pthread_mutex_unlock(&table_lock);
    if (cancel)
        rc = send_line(fd, "CANCEL %s", id);
    else
        rc = send_line(fd, "RUN %s %d %s", id, j->timeout, j->cmd);
    pthread_mutex_lock(&table_lock);
    if (rc != 0) {
        fprintf(stderr, "server: worker %d unreachable\n", w->num);
        w->alive = 0;
        shutdown(fd, SHUT_RDWR);       /* wake its connection thread */
    }
    w->sending = 0;
    pthread_cond_broadcast(&table_changed);
}

/* Free slot + QUEUED job: policy picks, journal RUNNING, then send RUN. */
static void dispatch(void)
{
    for (;;) {
        Worker *w = freest_worker();
        time_t now = time(NULL);
        char id[32];
        long waited;
        int eff;
        Job *j;

        if (w == NULL)
            return;
        if ((j = policy_next(now, &eff)) == NULL)
            return;
        waited = (long)(now - j->queued_at);
        if (record_state(j, ST_RUNNING, 0) != 0)
            persistence_failure();
        j->worker = (int)(w - workers);
        w->busy++;
        printf("server: job %s sent to worker %d (priority %d, waited %lds, "
               "effective %d)\n", job_id(j, id, sizeof id), w->num,
               j->priority, waited, eff);
        send_worker(w, j, 0);
    }
}

/* Do not retry a job while its cancellation is in flight. The pending
 * flag distinguishes a lost acknowledgement from a confirmed kill. */
static void worker_lost(int idx)
{
    Worker *w = &workers[idx];
    char id[32];
    int n;

    w->alive = 0;
    shutdown(w->fd, SHUT_RDWR);
    while (w->sending)
        pthread_cond_wait(&table_changed, &table_lock);

    for (n = 1; n <= job_count(); n++) {
        Job *j = job_at(n);
        if (j == NULL || j->worker != idx)
            continue;
        if (j->state == ST_RUNNING) {
            if (j->cancel_pending) {
                finish_job(j, ST_CANCELLED, 0, "", 0);
            } else {
                if (record_state(j, ST_QUEUED, 0) != 0)
                    persistence_failure();
                printf("server: job %s back to QUEUED (worker %d gone)\n",
                       job_id(j, id, sizeof id), w->num);
            }
        }
        j->worker = -1;
    }
    memset(w, 0, sizeof *w);
}

/* SUBMIT <timeout> <priority> <command...> */
static void handle_submit(int fd, char *args)
{
    char *sp1 = strchr(args, ' ');
    char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
    char id[32];
    int timeout, priority, rc;
    Job *j = NULL;

    if (sp1 == NULL || sp2 == NULL) {
        send_line(fd, "ERR usage: SUBMIT <timeout> <priority> <command>");
        return;
    }
    *sp1 = '\0';
    *sp2 = '\0';
    if (parse_int(args, 1, 86400 * 365, &timeout) != 0 ||
        parse_int(sp1 + 1, 0, 9, &priority) != 0) {
        send_line(fd, "ERR bad timeout or priority");
        return;
    }
    if (sp2[1] == '\0' || strlen(sp2 + 1) > CMD_MAX_LEN) {
        send_line(fd, "ERR empty or too long command");
        return;
    }

    pthread_mutex_lock(&table_lock);
    rc = record_submit(timeout, priority, sp2 + 1, &j);   /* journal first */
    if (rc == 0) {
        job_id(j, id, sizeof id);
        printf("server: job %s accepted: %s (timeout %d, priority %d)\n",
               id, j->cmd, timeout, priority);
        dispatch();
    }
    pthread_mutex_unlock(&table_lock);

    if (rc == 0)
        send_line(fd, "OK %s", id);                        /* then answer */
    else
        send_line(fd, "ERR job not accepted");
}

static void handle_status(int fd, const char *id)
{
    char text[64];
    Job *j;

    pthread_mutex_lock(&table_lock);
    j = job_find(id);
    if (j != NULL)
        state_text(j->state, j->code, text, sizeof text);
    pthread_mutex_unlock(&table_lock);

    if (j == NULL)
        send_line(fd, "UNKNOWN %s", id);
    else
        send_line(fd, "STATE %s %s", id, text);
}

/* A successful reply for a running job needs a worker acknowledgement.
 * A timeout or a lost reply is reported as an error to the caller. */
static void handle_cancel(int fd, const char *id)
{
    enum { A_UNKNOWN, A_CANCELLED, A_FINISHED, A_UNCONFIRMED } answer;
    Job *j;

    pthread_mutex_lock(&table_lock);
    j = job_find(id);
    if (j == NULL) {
        answer = A_UNKNOWN;
    } else if (state_is_final(j->state)) {
        answer = A_FINISHED;
    } else if (j->state == ST_QUEUED) {
        finish_job(j, ST_CANCELLED, 0, "", 0);
        answer = A_CANCELLED;
    } else {
        struct timespec deadline;
        int sent = 0;

        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += CANCEL_WAIT_SECONDS;
        j->cancel_pending = 1;
        while (j->state == ST_RUNNING && j->worker >= 0) {
            Worker *w = &workers[j->worker];

            if (!sent && w->alive && !w->sending) {
                send_worker(w, j, 1);
                sent = 1;
                /* A concurrent REPORT may have freed a slot during send. */
                dispatch();
                continue;
            }
            if (pthread_cond_timedwait(&table_changed, &table_lock,
                                       &deadline) != 0)
                break;
        }
        if (j->cancel_pending)
            answer = A_UNCONFIRMED;
        else if (j->state == ST_CANCELLED)
            answer = A_CANCELLED;
        else
            answer = A_FINISHED;
    }
    pthread_mutex_unlock(&table_lock);

    switch (answer) {
    case A_UNKNOWN:   send_line(fd, "UNKNOWN %s", id); break;
    case A_CANCELLED: send_line(fd, "CANCELLED %s", id); break;
    case A_FINISHED:  send_line(fd, "FINISHED %s", id); break;
    default:          send_line(fd, "ERR cancellation unconfirmed"); break;
    }
}

/* OUTPUT <id> <length>, then <length> raw bytes */
static void handle_fetch(int fd, const char *id)
{
    char path[64];
    char *buf = NULL;
    size_t len = 0;
    int state = 0;      /* 0 unknown, 1 not finished, 2 finished */
    Job *j;

    pthread_mutex_lock(&table_lock);
    j = job_find(id);
    if (j != NULL) {
        state = state_is_final(j->state) ? 2 : 1;
        out_path(j, path, sizeof path);
    }
    pthread_mutex_unlock(&table_lock);

    if (state == 0) {
        send_line(fd, "UNKNOWN %s", id);
        return;
    }
    if (state == 1) {
        send_line(fd, "NOTFINISHED %s", id);
        return;
    }
    /* Verify the entire result before announcing its length. An empty file
     * is valid, but a missing or unreadable result must never look empty. */
    int ofd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    struct stat sb;
    reader file;
    if (ofd < 0)
        goto unavailable;
    if (fstat(ofd, &sb) != 0 || !S_ISREG(sb.st_mode) ||
        sb.st_size < 0 || sb.st_size > OUTPUT_LIMIT)
        goto unavailable;
    len = (size_t)sb.st_size;
    if (len > 0) {
        buf = malloc(len);
        reader_init(&file, ofd);
        if (buf == NULL || read_exact(&file, buf, len) != 0)
            goto unavailable;
    }
    close(ofd);
    if (send_line(fd, "OUTPUT %s %zu", id, len) == 0 && len > 0)
        write_all(fd, buf, len);
    free(buf);
    return;

unavailable:
    if (ofd >= 0)
        close(ofd);
    free(buf);
    send_line(fd, "ERR output unavailable");
}

static void serve_client(int fd, char *line)
{
    if (strncmp(line, "SUBMIT ", 7) == 0)
        handle_submit(fd, line + 7);
    else if (strncmp(line, "STATUS ", 7) == 0)
        handle_status(fd, line + 7);
    else if (strncmp(line, "CANCEL ", 7) == 0)
        handle_cancel(fd, line + 7);
    else if (strncmp(line, "FETCH ", 6) == 0)
        handle_fetch(fd, line + 6);
    else
        send_line(fd, "ERR unknown request");
}

/* The worker refused to start this job. Avoid a RUN/BUSY loop:
 * wait for another completion, or retire an idle, unusable worker. */
static int handle_busy(int idx, const char *id)
{
    Worker *w = &workers[idx];
    Job *j;
    int retire = 0;

    pthread_mutex_lock(&table_lock);
    j = job_find(id);
    if (j != NULL && j->worker == idx && j->state == ST_RUNNING) {
        if (j->cancel_pending) {
            finish_job(j, ST_CANCELLED, 0, "", 0);
            j->cancel_pending = 0;      /* BUSY confirms it never started */
        } else if (record_state(j, ST_QUEUED, 0) != 0) {
            persistence_failure();
        }
        j->worker = -1;
        w->busy--;
        w->paused = 1;
        if (w->busy == 0) {
            w->alive = 0;
            retire = 1;
        }
        fprintf(stderr, "server: worker %d refused job %s\n", w->num, id);
        dispatch();
    }
    pthread_mutex_unlock(&table_lock);
    return retire ? -1 : 0;
}

/* REPORT <id> <length> <state words>, then <length> raw bytes */
static int handle_report(int idx, reader *r, char *args)
{
    char *sp1 = strchr(args, ' ');
    char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
    char *buf;
    jstate st;
    int len, code;
    Job *j;

    if (sp1 == NULL || sp2 == NULL)
        return -1;
    *sp1 = '\0';
    *sp2 = '\0';
    if (parse_int(sp1 + 1, 0, OUTPUT_LIMIT, &len) != 0 ||
        state_parse(sp2 + 1, &st, &code) != 0 || !state_is_final(st))
        return -1;
    if ((buf = malloc(len > 0 ? (size_t)len : 1)) == NULL)
        return -1;
    if (read_exact(r, buf, (size_t)len) != 0) {     /* died mid-report */
        free(buf);
        return -1;
    }

    pthread_mutex_lock(&table_lock);
    j = job_find(args);
    if (j != NULL && j->worker == idx) {
        if (j->state == ST_RUNNING)
            finish_job(j, st, code, buf, (size_t)len);
        j->cancel_pending = 0;
        j->worker = -1;
        workers[idx].busy--;
        workers[idx].paused = 0;
        dispatch();
    } else {
        fprintf(stderr, "server: worker %d reported %s, which it does not "
                        "hold\n", workers[idx].num, args);
    }
    pthread_mutex_unlock(&table_lock);
    free(buf);
    return 0;
}

static void serve_worker(int fd, reader *r, const char *hello)
{
    char line[LINE_MAX_LEN];
    int k, idx, num = 0;

    if (parse_int(hello + 6, 1, 1024, &k) != 0) {
        send_line(fd, "ERR usage: HELLO <K>");
        return;
    }
    /* A stalled peer must not pin a writer through the cancel window. */
    set_send_timeout(fd, 1);
    pthread_mutex_lock(&table_lock);
    for (idx = 0; idx < MAX_WORKERS && workers[idx].in_use; idx++)
        ;
    if (idx < MAX_WORKERS) {
        Worker *w = &workers[idx];
        w->in_use = 1;
        w->alive = 1;
        w->num = num = ++worker_seq;
        w->fd = fd;
        w->k = k;
        w->busy = 0;
        printf("server: worker %d connected, K=%d\n", num, k);
        dispatch();
    }
    pthread_mutex_unlock(&table_lock);
    if (idx == MAX_WORKERS) {
        send_line(fd, "ERR too many workers");
        return;
    }

    set_recv_timeout(fd, 0);
    while (read_line(r, line, sizeof line) == 1) {
        if (strncmp(line, "REPORT ", 7) == 0) {
            if (handle_report(idx, r, line + 7) != 0)
                break;
        } else if (strncmp(line, "BUSY ", 5) == 0) {
            if (handle_busy(idx, line + 5) != 0)
                break;
        } else {
            fprintf(stderr, "server: worker %d sent: %.60s\n", num, line);
        }
    }

    pthread_mutex_lock(&table_lock);
    printf("server: worker %d disconnected\n", num);
    worker_lost(idx);
    dispatch();
    pthread_cond_broadcast(&table_changed);
    pthread_mutex_unlock(&table_lock);
}

static void *connection(void *arg)
{
    int fd = (int)(intptr_t)arg;
    char line[LINE_MAX_LEN];
    reader r;

    reader_init(&r, fd);
    set_recv_timeout(fd, FIRST_LINE_TIMEOUT);
    set_send_timeout(fd, 10);
    /* a client that dies mid-line: read_line returns 0, nothing happens */
    if (read_line(&r, line, sizeof line) == 1) {
        if (strncmp(line, "HELLO ", 6) == 0)
            serve_worker(fd, &r, line);
        else
            serve_client(fd, line);
    }
    close(fd);
    return NULL;
}

static void on_signal(int sig)
{
    int saved = errno;
    char c = (char)sig;

    (void)!write(sig_pipe[1], &c, 1);
    errno = saved;
}

int main(int argc, char **argv)
{
    struct sigaction sa;
    pthread_attr_t attr;
    int port, lfd;

    if (argc != 2 || parse_int(argv[1], 1, 65535, &port) != 0) {
        fprintf(stderr, "usage: server <port>\n");
        return 64;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    if (mkdir(OUT_DIR, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "server: cannot create %s/: %s\n", OUT_DIR, strerror(errno));
        return 1;
    }
    struct stat out_stat;
    if (stat(OUT_DIR, &out_stat) != 0 || !S_ISDIR(out_stat.st_mode)) {
        fprintf(stderr, "server: %s must be a directory\n", OUT_DIR);
        return 1;
    }
    if (recovery_start(JOURNAL_PATH) != 0) {
        fprintf(stderr, "server: cannot open %s: %s\n", JOURNAL_PATH, strerror(errno));
        return 1;
    }
    lfd = tcp_listen(port);
    if (lfd < 0) {
        fprintf(stderr, "server: cannot listen on port %d: %s\n", port, strerror(errno));
        return 1;
    }
    if (pipe(sig_pipe) != 0) {
        perror("server: pipe");
        return 1;
    }
    set_cloexec(sig_pipe[0]);
    set_cloexec(sig_pipe[1]);
    fcntl(sig_pipe[1], F_SETFL, O_NONBLOCK);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    printf("server: listening on port %d\n", port);

    for (;;) {
        struct pollfd pf[2];
        struct sockaddr_in peer;
        socklen_t plen = sizeof peer;
        sigset_t all, old;
        pthread_t t;
        int cfd;

        pf[0].fd = lfd;         pf[0].events = POLLIN; pf[0].revents = 0;
        pf[1].fd = sig_pipe[0]; pf[1].events = POLLIN; pf[1].revents = 0;
        if (poll(pf, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            perror("server: poll");
            break;
        }
        if (pf[1].revents & POLLIN)
            break;                      /* SIGTERM or SIGINT */
        if (!(pf[0].revents & POLLIN))
            continue;
        cfd = accept(lfd, (struct sockaddr *)&peer, &plen);
        if (cfd < 0)
            continue;
        set_cloexec(cfd);
        printf("server: client connected from %s\n", inet_ntoa(peer.sin_addr));
        /* threads start with signals blocked: SIGTERM reaches main only */
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, &old);
        if (pthread_create(&t, &attr, connection, (void *)(intptr_t)cfd) != 0)
            close(cfd);
        pthread_sigmask(SIG_SETMASK, &old, NULL);
    }

    printf("server: SIGTERM, closing port %d and exiting\n", port);
    close(lfd);
    return 0;
}
