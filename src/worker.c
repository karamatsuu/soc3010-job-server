/* worker.c - the Worker and limits component.
 *
 *   ./worker <server-host> <server-port> [K]
 *
 * Connects to the server, says "HELLO <K>", then runs the jobs the server
 * sends ("RUN <id> <timeout> <cmd>") and answers each with
 * "REPORT <id> <len> <state>" followed by <len> bytes of captured output.
 * The wire format is in docs/PROTOCOL.md.
 *
 * One process, one thread, one poll() loop. poll watches:
 *   - the server socket (RUN / CANCEL in, queued replies out);
 *   - one pipe per running job (its stdout + stderr);
 *   - a self-pipe: the SIGCHLD and SIGTERM handlers only write one byte to
 *     it, so all the real work happens in the loop, never in a handler.
 * Timeouts are poll's own timeout: the time to the nearest job deadline.
 *
 * Every job runs in its own process group, so a kill takes everything the
 * job started: kill(-pgid, SIGKILL). The worker remembers why it killed a
 * job, because waitpid cannot tell a timeout from a cancel from a stranger's
 * kill (Details 1 section 4.2).
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_SLOTS   1024
#define ID_MAX      64                   /* longest job id, with the '\0'  */
#define LINE_MAX_IN 8192                 /* longest line from the server   */
#define OUT_MAX     (1024 * 1024)        /* = server OUTPUT_LIMIT (proto.h); rest cut */
#define SHUTDOWN_MS 1500                 /* stay well inside the 2 s limit */
#define STARTUP_MS  1500                 /* allow the server time to listen */

/* Why the worker killed a job. Checked BEFORE WIFSIGNALED when the job is
 * reported: this is what turns a timeout kill into KILLED TIMEOUT. */
typedef enum { WHY_NONE, WHY_TIMEOUT, WHY_CANCEL, WHY_SHUTDOWN } kill_why;

typedef struct {
    int       used;
    char      id[ID_MAX];
    pid_t     pid;              /* also the job's process-group id         */
    int       fd;               /* read end of its pipe; -1 after EOF      */
    char     *out;              /* captured stdout + stderr                */
    size_t    len, cap;
    long long deadline;         /* CLOCK_MONOTONIC, in ms                  */
    kill_why  why;              /* WHY_NONE until the worker kills it      */
    int       reaped;           /* waitpid has collected it                */
    int       wstatus;
    int       reporting;        /* output owned by a pending REPORT        */
} slot;

/* A job keeps its slot until its entire REPORT is sent. The server never
 * assigns more than K outstanding jobs. Leave room for a BUSY reply too. */
typedef struct {
    char   header[ID_MAX + 128];
    size_t hlen, sent;
    slot  *job;                 /* NULL for HELLO and BUSY (no body) */
} reply;

#define REPLY_CAP (MAX_SLOTS + 1)
static reply replies[REPLY_CAP];
static int first_reply, nreplies;

static slot  *slots;
static int    nslots;           /* K */
static int    srv = -1;         /* socket to the server                    */
static int    selfpipe[2] = { -1, -1 };
static volatile sig_atomic_t got_term;

static char   inbuf[LINE_MAX_IN];
static size_t inlen;
static int    skipping;         /* dropping the rest of an overlong line   */

/* ------------------------------------------------------------- helpers */

static long long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The worker is single-threaded and never forks from a signal handler.
 * Set the flags before fork so this works on systems without pipe2 too.
 * A job's stdout must stay blocking; only the signal pipe needs two
 * nonblocking ends. */
static int make_pipe(int p[2], int signal_pipe)
{
    if (pipe(p) < 0)
        return -1;
    if (fcntl(p[0], F_SETFD, FD_CLOEXEC) < 0 ||
        fcntl(p[1], F_SETFD, FD_CLOEXEC) < 0 ||
        fcntl(p[0], F_SETFL, O_NONBLOCK) < 0 ||
        (signal_pipe && fcntl(p[1], F_SETFL, O_NONBLOCK) < 0)) {
        int saved = errno;
        close(p[0]);
        close(p[1]);
        errno = saved;
        return -1;
    }
    return 0;
}

static slot *find_slot(const char *id)
{
    for (int i = 0; i < nslots; i++)
        if (slots[i].used && strcmp(slots[i].id, id) == 0)
            return &slots[i];
    return NULL;
}

static slot *free_slot(void)
{
    for (int i = 0; i < nslots; i++)
        if (!slots[i].used)
            return &slots[i];
    return NULL;
}

/* Kill everything the job started and remember why. */
static void kill_job(slot *s, kill_why why)
{
    if (s->why == WHY_NONE)
        s->why = why;
    kill(-s->pid, SIGKILL);
}

/* ------------------------------------------------------------- signals */

static void on_signal(int sig)
{
    int saved = errno;
    char c = (sig == SIGCHLD) ? 'C' : 'T';

    if (sig != SIGCHLD)
        got_term = 1;
    /* write() is async-signal-safe; the pipe is non-blocking, so a full
     * pipe just drops the byte (one pending byte is enough to wake us). */
    if (write(selfpipe[1], &c, 1) < 0) { /* nothing to do */ }
    errno = saved;
}

static void install_signals(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, NULL);

    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, NULL);
    sa.sa_flags = 0;    /* allow termination to interrupt connect() */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
}

/* ---------------------------------------------------------- run a job */

/* The only place that forks (Details 1 section 7). Returns 0 or -1. */
static int run_job(slot *s, const char *id, int timeout, const char *cmd)
{
    int p[2];
    pid_t pid;

    if (make_pipe(p, 0) < 0)
        return -1;

    pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        return -1;
    }

    if (pid == 0) {
        /* Child: own process group, output into the pipe, clean signals. */
        struct sigaction sa;
        sigset_t none;
        int devnull;

        setpgid(0, 0);
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_DFL;
        sigaction(SIGCHLD, &sa, NULL);
        sigaction(SIGPIPE, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);

        devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (devnull >= 0)
            dup2(devnull, STDIN_FILENO);
        dup2(p[1], STDOUT_FILENO);       /* dup2 clears CLOEXEC on 1 and 2 */
        dup2(p[1], STDERR_FILENO);       /* stderr too: "No such file"     */
        /* Everything else (socket, pipes, self-pipe) is O_CLOEXEC. */
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }

    /* Parent. setpgid here as well: whichever side runs first wins, so the
     * group exists before we could ever need to kill it. */
    setpgid(pid, pid);
    close(p[1]);

    memset(s, 0, sizeof *s);
    s->used = 1;
    snprintf(s->id, sizeof s->id, "%s", id);
    s->pid = pid;
    s->fd = p[0];
    s->deadline = now_ms() + (long long)timeout * 1000;
    s->why = WHY_NONE;
    printf("worker: job %s started (pid %d, timeout %d s)\n",
           s->id, (int)pid, timeout);
    return 0;
}

/* Read what the job wrote. Called while it runs, not after: a pipe holds
 * about 64 KB, and a child writing more would block forever. */
static void read_output(slot *s)
{
    char buf[65536];

    /* A continuously writing child must not starve CANCEL or deadlines. */
    for (int reads = 0; reads < 16; reads++) {
        ssize_t n = read(s->fd, buf, sizeof buf);
        if (n > 0) {
            size_t keep = (size_t)n;
            if (s->len + keep > OUT_MAX)
                keep = OUT_MAX - s->len; /* over the cap: read and drop */
            if (keep > 0) {
                if (s->len + keep > s->cap) {
                    size_t cap = s->cap ? s->cap : 4096;
                    while (cap < s->len + keep)
                        cap *= 2;
                    char *out = realloc(s->out, cap);
                    if (out == NULL)
                        keep = 0;        /* no memory: drop, keep draining */
                    else {
                        s->out = out;
                        s->cap = cap;
                    }
                }
                if (keep > 0) {
                    memcpy(s->out + s->len, buf, keep);
                    s->len += keep;
                }
            }
            continue;
        }
        if (n == 0) {                    /* EOF: nobody holds the pipe now */
            close(s->fd);
            s->fd = -1;
            return;
        }
        if (errno == EINTR)
            continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            close(s->fd);
            s->fd = -1;
        }
        return;
    }
}

/* Collect every finished child. No zombies. */
static void reap_children(void)
{
    pid_t pid;
    int st;

    while ((pid = waitpid(-1, &st, WNOHANG)) > 0) {
        for (int i = 0; i < nslots; i++) {
            slot *s = &slots[i];
            if (s->used && !s->reaped && s->pid == pid) {
                s->reaped = 1;
                s->wstatus = st;
                /* The shell is gone; take anything it left running in its
                 * group too, or a "cmd &" would hold the pipe open forever. */
                kill(-pid, SIGKILL);
                break;
            }
        }
    }
}

/* The state line, in the words of Details 1 section 5.3. */
static void state_of(const slot *s, char *out, size_t cap)
{
    if (s->why == WHY_TIMEOUT)
        snprintf(out, cap, "KILLED TIMEOUT");
    else if (s->why == WHY_CANCEL)
        snprintf(out, cap, "CANCELLED");
    else if (s->why == WHY_SHUTDOWN)
        snprintf(out, cap, "KILLED SIGNAL 9");
    else if (WIFEXITED(s->wstatus))
        snprintf(out, cap, "DONE %d", WEXITSTATUS(s->wstatus));
    else if (WIFSIGNALED(s->wstatus))
        snprintf(out, cap, "KILLED SIGNAL %d", WTERMSIG(s->wstatus));
    else
        snprintf(out, cap, "KILLED SIGNAL 0");
}

static void release_slot(slot *s)
{
    if (s->fd >= 0)
        close(s->fd);
    free(s->out);
    memset(s, 0, sizeof *s);
    s->fd = -1;
}

static void queue_reply(const char *id, slot *s)
{
    reply *r;
    char state[64];

    if (nreplies == REPLY_CAP) {
        /* Peer exceeded the negotiated capacity. Disconnect so the server
         * requeues its jobs instead of dropping a reply mid-stream. */
        shutdown(srv, SHUT_RDWR);
        return;
    }
    r = &replies[(first_reply + nreplies) % REPLY_CAP];
    nreplies++;
    r->job = s;
    r->sent = 0;
    if (s == NULL) {
        r->hlen = snprintf(r->header, sizeof r->header, "BUSY %s\n", id);
        return;
    }
    s->reporting = 1;
    state_of(s, state, sizeof state);
    printf("worker: job %s finished: %s (%zu bytes of output)\n",
           id, state, s->len);
    r->hlen = snprintf(r->header, sizeof r->header, "REPORT %s %zu %s\n",
                       id, s->len, state);
}

/* Make one nonblocking write per turn. The next frame cannot start until
 * this header and all its output have gone out, even if CANCEL arrives. */
static int write_reply(void)
{
    reply *r = &replies[first_reply];
    slot *s = r->job;
    size_t total = r->hlen + (s ? s->len : 0);
    ssize_t n;

    if (!s || r->sent < r->hlen)
        n = send(srv, r->header + r->sent, r->hlen - r->sent, MSG_NOSIGNAL);
    else
        n = send(srv, s->out + (r->sent - r->hlen), total - r->sent,
                 MSG_NOSIGNAL);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
        return 0;
    if (n <= 0)
        return -1;
    r->sent += (size_t)n;
    if (r->sent == total) {
        if (s)
            release_slot(s);
        first_reply = (first_reply + 1) % REPLY_CAP;
        nreplies--;
    }
    return 0;
}

static void finish_done_jobs(void)
{
    for (int i = 0; i < nslots; i++) {
        slot *s = &slots[i];
        if (s->used && s->reaped && s->fd < 0 && !s->reporting)
            queue_reply(s->id, s);
    }
}

static void check_deadlines(void)
{
    long long t = now_ms();

    for (int i = 0; i < nslots; i++) {
        slot *s = &slots[i];
        if (s->used && !s->reaped && s->why == WHY_NONE && t >= s->deadline) {
            printf("worker: job %s timed out\n", s->id);
            kill_job(s, WHY_TIMEOUT);
        }
    }
}

/* ------------------------------------------------ messages from server */

static void handle_line(char *line)
{
    if (strncmp(line, "RUN ", 4) == 0 || strncmp(line, "JOB ", 4) == 0) {
        /* RUN/JOB <id> <timeout> <cmd...> (server dispatch verb) */
        char *id = line + 4, *p, *end, *cmd;
        long timeout;
        slot *s;

        p = strchr(id, ' ');
        if (p == NULL || p == id || p - id >= ID_MAX) {
            fprintf(stderr, "worker: bad JOB line ignored\n");
            return;
        }
        *p++ = '\0';
        errno = 0;
        timeout = strtol(p, &end, 10);
        if (errno || end == p || *end != ' ' || timeout < 1 ||
            timeout > 86400 * 365) {     /* same range as SUBMIT */
            fprintf(stderr, "worker: bad timeout in JOB %s ignored\n", id);
            return;
        }
        cmd = end + 1;
        if (*cmd == '\0') {
            fprintf(stderr, "worker: empty command in JOB %s ignored\n", id);
            return;
        }
        if (find_slot(id) != NULL) {
            fprintf(stderr, "worker: job %s is already running\n", id);
            return;
        }
        s = free_slot();
        if (s == NULL || run_job(s, id, (int)timeout, cmd) < 0) {
            /* No free slot (or fork failed): hand it back to the server. */
            fprintf(stderr, "worker: cannot take job %s, sending BUSY\n", id);
            queue_reply(id, NULL);
        }
        return;
    }

    if (strncmp(line, "CANCEL ", 7) == 0) {
        slot *s = find_slot(line + 7);
        /* Not ours or already finished: ignore; the server answers
         * ALREADY FINISHED. A job already reaped keeps its real result. */
        if (s != NULL && !s->reaped) {
            printf("worker: job %s cancelled\n", s->id);
            kill_job(s, WHY_CANCEL);
        }
        return;
    }

    if (*line != '\0')
        fprintf(stderr, "worker: unknown message ignored: %.80s\n", line);
}

/* Read from the server and handle every complete line. Returns -1 when the
 * server has closed the connection or it failed. */
static int read_server(void)
{
    ssize_t n = recv(srv, inbuf + inlen, sizeof inbuf - inlen, 0);
    size_t start = 0;

    if (n < 0)
        return (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
    if (n == 0)
        return -1;
    inlen += (size_t)n;

    for (size_t i = 0; i < inlen && !got_term; i++) {
        if (inbuf[i] != '\n')
            continue;
        inbuf[i] = '\0';
        if (i > start && inbuf[i - 1] == '\r')
            inbuf[i - 1] = '\0';
        if (!skipping)
            handle_line(inbuf + start);
        skipping = 0;
        start = i + 1;
    }
    memmove(inbuf, inbuf + start, inlen - start);
    inlen -= start;
    if (inlen == sizeof inbuf) {         /* a line longer than the buffer */
        fprintf(stderr, "worker: overlong line from server dropped\n");
        inlen = 0;
        skipping = 1;
    }
    return 0;
}

/* ------------------------------------------------------------ shutdown */

/* Kill every job, reap it, read the rest of its output, and (if asked and
 * the server is still there) report it. Never hangs: everything is bounded
 * by SHUTDOWN_MS. Called on SIGTERM (report = 1) and when the server is
 * gone (report = 0). */
static void shut_down(int report)
{
    long long until = now_ms() + SHUTDOWN_MS;

    reap_children();
    for (int i = 0; i < nslots; i++)
        if (slots[i].used && !slots[i].reaped)
            kill_job(&slots[i], WHY_SHUTDOWN);

    for (;;) {
        int pending = 0;
        long long left;

        reap_children();
        for (int i = 0; i < nslots; i++) {
            slot *s = &slots[i];
            if (!s->used)
                continue;
            if (s->fd >= 0)
                read_output(s);
            if (!s->reaped || s->fd >= 0)
                pending = 1;
        }
        left = until - now_ms();
        if (!pending || left <= 0)
            break;
        poll(NULL, 0, left < 20 ? (int)left : 20);
    }

    if (report && srv >= 0) {
        /* Finish any partial REPORT first. All jobs share the same deadline,
         * including the time spent killing and collecting the children. */
        struct pollfd out = { .fd = srv, .events = POLLOUT };
        finish_done_jobs();
        while (nreplies) {
            long long left = until - now_ms();
            if (left <= 0)
                break;
            int ready = poll(&out, 1, (int)left);
            if (ready < 0 && errno == EINTR)
                continue;
            if (ready <= 0 || !(out.revents & POLLOUT) || write_reply() < 0)
                break;
        }
    }
    reap_children();
    for (int i = 0; i < nslots; i++)
        if (slots[i].used)
            release_slot(&slots[i]);
}

/* ---------------------------------------------------------------- main */

static int connect_to(const char *host, const char *port)
{
    struct addrinfo hints, *res, *ai;
    int fd = -1;
    long long until;

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0)
        return -1;
    /* The server may still be replaying its journal when we start.
     * Retry refused connections only during startup, never after HELLO. */
    until = now_ms() + STARTUP_MS;
    while (!got_term) {
        int refused = 0;
        for (ai = res; ai != NULL && !got_term; ai = ai->ai_next) {
            fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (fd < 0)
                continue;
            if (fcntl(fd, F_SETFD, FD_CLOEXEC) == 0) {
                if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0)
                    break;
                if (errno == ECONNREFUSED)
                    refused = 1;
            }
            close(fd);
            fd = -1;
        }
        if (fd >= 0 || !refused || got_term || now_ms() >= until)
            break;
        poll(NULL, 0, 50);
    }
    freeaddrinfo(res);
    return fd;
}

int main(int argc, char **argv)
{
    reply *hello = &replies[0];
    char *end;
    long k = 1;

    if (argc != 3 && argc != 4) {
        fprintf(stderr, "usage: %s <server-host> <server-port> [K]\n",
                argv[0]);
        return 2;
    }
    if (argc == 4) {
        errno = 0;
        k = strtol(argv[3], &end, 10);
        if (errno || end == argv[3] || *end != '\0' || k < 1 || k > MAX_SLOTS) {
            fprintf(stderr, "worker: K must be a number from 1 to 1024\n");
            return 2;
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);

    nslots = (int)k;
    slots = calloc((size_t)nslots, sizeof *slots);
    if (slots == NULL) {
        perror("worker: calloc");
        return 1;
    }
    for (int i = 0; i < nslots; i++)
        slots[i].fd = -1;

    if (make_pipe(selfpipe, 1) < 0) {
        perror("worker: signal pipe");
        return 1;
    }
    install_signals();

    srv = connect_to(argv[1], argv[2]);
    if (got_term)
        return 0;
    if (srv < 0) {
        fprintf(stderr, "worker: cannot connect to %s:%s\n", argv[1], argv[2]);
        return 1;
    }
    if (fcntl(srv, F_SETFL, O_NONBLOCK) < 0) {
        perror("worker: nonblocking socket");
        return 1;
    }
    /* Send the handshake through the same short-write path as all replies. */
    hello->hlen = snprintf(hello->header, sizeof hello->header, "HELLO %d\n", nslots);
    nreplies = 1;
    printf("worker: connected to %s:%s, K=%d\n", argv[1], argv[2], nslots);

    for (;;) {
        struct pollfd pfd[2 + MAX_SLOTS];
        int owner[2 + MAX_SLOTS];             /* slot index for pfd[i], or -1  */
        int n = 0, timeout = -1;
        long long t = now_ms();

        if (got_term) {
            printf("worker: SIGTERM, killing jobs and exiting\n");
            shut_down(1);
            if (srv >= 0)
                close(srv);
            return 0;
        }

        pfd[n].fd = srv;
        pfd[n].events = POLLIN | (nreplies ? POLLOUT : 0);
        owner[n++] = -1;
        pfd[n].fd = selfpipe[0]; pfd[n].events = POLLIN; owner[n++] = -1;
        for (int i = 0; i < nslots; i++) {
            slot *s = &slots[i];
            if (!s->used)
                continue;
            if (s->fd >= 0) {
                pfd[n].fd = s->fd;
                pfd[n].events = POLLIN;
                owner[n++] = i;
            }
            if (!s->reaped && s->why == WHY_NONE) {
                long long left = s->deadline - t;
                int ms = left <= 0 ? 0 : (left > 60000 ? 60000 : (int)left);
                if (timeout < 0 || ms < timeout)
                    timeout = ms;
            }
        }

        if (poll(pfd, (nfds_t)n, timeout) < 0) {
            if (errno == EINTR)
                continue;               /* revents is undefined on error */
            perror("worker: poll");
            shut_down(0);
            return 1;
        }

        if (got_term)
            continue;
        if (pfd[1].revents & POLLIN) {   /* a signal arrived */
            char drain[64];
            while (read(selfpipe[0], drain, sizeof drain) > 0)
                ;
            reap_children();
        }
        for (int i = 2; i < n; i++)
            if (pfd[i].revents & (POLLIN | POLLHUP | POLLERR))
                read_output(&slots[owner[i]]);
        if (pfd[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            if (read_server() < 0) {
                printf("worker: server closed the connection, exiting\n");
                shut_down(0);
                return 1;
            }
        }
        check_deadlines();
        finish_done_jobs();
        if (nreplies && (pfd[0].revents & POLLOUT) && write_reply() < 0) {
            perror("worker: send");
            shut_down(0);
            return 1;
        }
    }
}
