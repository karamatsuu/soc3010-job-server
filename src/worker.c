/* worker.c - ./worker <server-host> <server-port> [K]
 * Component: Worker and limits.
 *
 * One poll() loop over: the server socket, each job's output pipe, and a
 * self-pipe written by the SIGCHLD/SIGTERM handlers. The poll timeout is the
 * nearest job deadline. Every kill is kill(-pgid, SIGKILL); slot.why records
 * why, because waitpid cannot tell a timeout from a cancel.
 */
#include "proto.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { WHY_NONE, WHY_TIMEOUT, WHY_CANCEL, WHY_SHUTDOWN };

typedef struct {
    int     used;
    char    id[64];
    pid_t   pid;            /* also the process group id */
    int     out_fd;         /* read end of the pipe, -1 when closed */
    char   *out;
    size_t  out_len, out_cap;
    int     reaped, wstatus;
    int     why;
    double  deadline;
} Slot;

static Slot  *slots;
static int    K = 1;
static int    srv = -1;
static reader rd;
static int    sigp[2];
static volatile sig_atomic_t got_term;

static double now_mono(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

static void on_signal(int sig)
{
    int saved = errno;

    if (sig == SIGTERM || sig == SIGINT)
        got_term = 1;
    (void)!write(sigp[1], "x", 1);
    errno = saved;
}

static void keep_output(Slot *s, const char *buf, size_t n)
{
    size_t room = OUTPUT_LIMIT - s->out_len;

    if (n > room)
        n = room;                       /* beyond the limit: read and drop */
    if (n == 0)
        return;
    if (s->out_len + n > s->out_cap) {
        size_t cap = s->out_cap ? s->out_cap * 2 : 4096;
        char *p;

        while (cap < s->out_len + n)
            cap *= 2;
        if (cap > OUTPUT_LIMIT)
            cap = OUTPUT_LIMIT;
        if ((p = realloc(s->out, cap)) == NULL)
            return;
        s->out = p;
        s->out_cap = cap;
    }
    memcpy(s->out + s->out_len, buf, n);
    s->out_len += n;
}

/* max_reads < 0: until the pipe is empty. */
static void read_output(Slot *s, int max_reads)
{
    char buf[8192];

    while (s->out_fd >= 0 && max_reads-- != 0) {
        ssize_t n = read(s->out_fd, buf, sizeof buf);

        if (n > 0) {
            keep_output(s, buf, (size_t)n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && errno == EAGAIN)
            return;
        close(s->out_fd);               /* EOF */
        s->out_fd = -1;
    }
}

static int run_job(Slot *s, const char *id, int timeout, const char *cmd)
{
    int p[2];
    pid_t pid;

    if (pipe(p) != 0)
        return -1;
    set_cloexec(p[0]);
    set_cloexec(p[1]);
    pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        return -1;
    }
    if (pid == 0) {
        sigset_t none;
        int null = open("/dev/null", O_RDONLY);

        setpgid(0, 0);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        if (null > 0) {
            dup2(null, 0);
            close(null);
        }
        dup2(p[1], 1);                  /* stdout and stderr share one pipe */
        dup2(p[1], 2);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    setpgid(pid, pid);
    close(p[1]);                        /* else EOF never comes */
    fcntl(p[0], F_SETFL, O_NONBLOCK);

    memset(s, 0, sizeof *s);
    s->used = 1;
    snprintf(s->id, sizeof s->id, "%s", id);
    s->pid = pid;
    s->out_fd = p[0];
    s->deadline = now_mono() + timeout;
    return 0;
}

static void kill_job(Slot *s, int why)
{
    if (s->used && !s->reaped && s->why == WHY_NONE) {
        s->why = why;
        kill(-s->pid, SIGKILL);         /* the whole group: sh and its children */
    }
}

static void reap_children(void)
{
    pid_t pid;
    int st, i;

    while ((pid = waitpid(-1, &st, WNOHANG)) > 0)
        for (i = 0; i < K; i++)
            if (slots[i].used && !slots[i].reaped && slots[i].pid == pid) {
                slots[i].reaped = 1;
                slots[i].wstatus = st;
            }
}

static void report(const char *id, const char *text, const char *out, size_t len)
{
    printf("worker: %s %s\n", id, text);
    if (srv < 0)
        return;
    if (send_line(srv, "REPORT %s %zu %s", id, len, text) != 0 ||
        write_all(srv, out, len) != 0)
        fprintf(stderr, "worker: could not report %s\n", id);
}

static void finish(Slot *s)
{
    char text[64];
    int st = s->wstatus;

    if (s->out_fd >= 0) {
        read_output(s, -1);
        if (s->out_fd >= 0) {           /* a background child still holds it */
            close(s->out_fd);
            s->out_fd = -1;
        }
    }
    if (WIFSIGNALED(st) && s->why == WHY_TIMEOUT)
        state_text(ST_KILLED, KILLED_TIMEOUT, text, sizeof text);
    else if (WIFSIGNALED(st) && s->why == WHY_CANCEL)
        state_text(ST_CANCELLED, 0, text, sizeof text);
    else if (WIFSIGNALED(st))
        state_text(ST_KILLED, WTERMSIG(st), text, sizeof text);
    else
        state_text(ST_DONE, WEXITSTATUS(st), text, sizeof text);
    report(s->id, text, s->out, s->out_len);
    free(s->out);
    memset(s, 0, sizeof *s);
    s->out_fd = -1;
}

/* SIGTERM or the server is gone: kill, reap, report (best effort), exit. */
static void stop_all(int code)
{
    int i, n = 0;

    for (i = 0; i < K; i++)
        if (slots[i].used && !slots[i].reaped) {
            kill_job(&slots[i], WHY_SHUTDOWN);
            n++;
        }
    printf("worker: stopping, killing %d running job(s)\n", n);
    for (i = 0; i < K; i++) {
        Slot *s = &slots[i];
        pid_t r;

        if (!s->used || s->reaped)
            continue;
        do
            r = waitpid(s->pid, &s->wstatus, 0);
        while (r < 0 && errno == EINTR);
        s->reaped = 1;
    }
    for (i = 0; i < K; i++)
        if (slots[i].used)
            finish(&slots[i]);
    if (srv >= 0)
        close(srv);
    printf("worker: exiting\n");
    exit(code);
}

/* RUN <id> <timeout> <command...> */
static void start_job(char *args)
{
    char *sp1 = strchr(args, ' ');
    char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
    int timeout, i;

    if (sp1 == NULL || sp2 == NULL)
        return;
    *sp1 = '\0';
    *sp2 = '\0';
    if (parse_int(sp1 + 1, 1, 86400 * 365, &timeout) != 0 || sp2[1] == '\0')
        return;
    for (i = 0; i < K && slots[i].used; i++)
        ;
    if (i == K) {
        fprintf(stderr, "worker: no free slot for %s\n", args);
        return;
    }
    printf("worker: running %s (timeout %ds): %s\n", args, timeout, sp2 + 1);
    if (run_job(&slots[i], args, timeout, sp2 + 1) != 0) {
        char msg[160];
        int len = snprintf(msg, sizeof msg, "worker: cannot start the job: %s\n",
                           strerror(errno));
        report(args, "DONE 126", msg, (size_t)len);
    }
}

static void cancel_job(const char *id)
{
    int i;

    for (i = 0; i < K; i++)
        if (slots[i].used && strcmp(slots[i].id, id) == 0 && !slots[i].reaped) {
            printf("worker: cancelling %s\n", id);
            kill_job(&slots[i], WHY_CANCEL);
        }
}

static void server_input(void)
{
    char line[LINE_MAX_LEN];
    int got;

    if (reader_fill(&rd) <= 0) {
        printf("worker: lost the server\n");
        close(srv);
        srv = -1;
        stop_all(1);
    }
    while ((got = reader_take_line(&rd, line, sizeof line)) == 1) {
        if (strncmp(line, "RUN ", 4) == 0)
            start_job(line + 4);
        else if (strncmp(line, "CANCEL ", 7) == 0)
            cancel_job(line + 7);
        else
            fprintf(stderr, "worker: server says: %.80s\n", line);
    }
    if (got < 0) {
        fprintf(stderr, "worker: line from server too long\n");
        stop_all(1);
    }
}

static void loop(void)
{
    struct pollfd *pf = calloc((size_t)K + 2, sizeof *pf);
    Slot **who = calloc((size_t)K + 2, sizeof *who);

    if (pf == NULL || who == NULL) {
        perror("worker");
        stop_all(1);
    }
    for (;;) {
        double now = now_mono();
        int n = 0, timeout_ms = -1, i;
        char drain[64];

        pf[n].fd = sigp[0]; pf[n].events = POLLIN; who[n++] = NULL;
        pf[n].fd = srv;     pf[n].events = POLLIN; who[n++] = NULL;
        for (i = 0; i < K; i++) {
            Slot *s = &slots[i];
            if (!s->used)
                continue;
            if (s->out_fd >= 0) {
                pf[n].fd = s->out_fd;
                pf[n].events = POLLIN;
                who[n++] = s;
            }
            if (!s->reaped && s->why == WHY_NONE) {
                double ms = (s->deadline - now) * 1000.0 + 1;
                int t = ms < 0 ? 0 : ms > 60000 ? 60000 : (int)ms;
                if (timeout_ms < 0 || t < timeout_ms)
                    timeout_ms = t;
            }
        }
        for (i = 0; i < n; i++)
            pf[i].revents = 0;
        if (poll(pf, (nfds_t)n, timeout_ms) < 0 && errno != EINTR) {
            perror("worker: poll");
            stop_all(1);
        }

        if (pf[0].revents & POLLIN)
            while (read(sigp[0], drain, sizeof drain) > 0)
                ;
        reap_children();
        if (got_term) {
            printf("worker: SIGTERM\n");
            stop_all(0);
        }
        if (pf[1].revents & (POLLIN | POLLHUP | POLLERR))
            server_input();
        for (i = 2; i < n; i++)
            if (pf[i].revents && who[i]->used)
                read_output(who[i], 16);

        now = now_mono();
        for (i = 0; i < K; i++) {
            Slot *s = &slots[i];
            if (s->used && !s->reaped && s->why == WHY_NONE && now >= s->deadline) {
                printf("worker: %s timed out, killing its process group\n", s->id);
                kill_job(s, WHY_TIMEOUT);
            }
        }
        for (i = 0; i < K; i++)
            if (slots[i].used && slots[i].reaped)
                finish(&slots[i]);
    }
}

int main(int argc, char **argv)
{
    struct sigaction sa;
    int portnum, tries, i;

    if (argc < 3 || argc > 4 || parse_int(argv[2], 1, 65535, &portnum) != 0 ||
        (argc == 4 && parse_int(argv[3], 1, 256, &K) != 0)) {
        fprintf(stderr, "usage: worker <server-host> <server-port> [K]\n");
        return 64;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    if (pipe(sigp) != 0) {
        perror("worker: pipe");
        return 1;
    }
    for (i = 0; i < 2; i++) {
        set_cloexec(sigp[i]);
        fcntl(sigp[i], F_SETFL, O_NONBLOCK);
    }
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    for (tries = 0; tries < 10 && !got_term; tries++) {
        struct timespec pause = { 0, 200 * 1000 * 1000 };

        if ((srv = tcp_connect(argv[1], argv[2])) >= 0)
            break;
        nanosleep(&pause, NULL);
    }
    if (srv < 0) {
        fprintf(stderr, "worker: cannot connect to %s:%s\n", argv[1], argv[2]);
        return 3;
    }
    set_send_timeout(srv, 1);
    reader_init(&rd, srv);
    slots = calloc((size_t)K, sizeof *slots);
    if (slots == NULL)
        return 1;
    for (i = 0; i < K; i++)
        slots[i].out_fd = -1;

    printf("worker: connected to %s:%s, K=%d\n", argv[1], argv[2], K);
    if (send_line(srv, "HELLO %d", K) != 0) {
        fprintf(stderr, "worker: cannot talk to the server\n");
        return 1;
    }
    loop();
    return 0;
}
