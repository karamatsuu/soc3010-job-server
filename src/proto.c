/* proto.c - line I/O, TCP helpers, state names. */
#include "proto.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

void reader_init(reader *r, int fd)
{
    r->fd = fd;
    r->len = 0;
}

long reader_fill(reader *r)
{
    ssize_t n;

    if (r->len == sizeof r->buf)
        return -1;
    do
        n = read(r->fd, r->buf + r->len, sizeof r->buf - r->len);
    while (n < 0 && errno == EINTR);
    if (n > 0)
        r->len += (size_t)n;
    return (long)n;
}

int reader_take_line(reader *r, char *line, size_t size)
{
    char *nl = memchr(r->buf, '\n', r->len);
    size_t n, used;

    if (nl == NULL)
        return r->len == sizeof r->buf ? -1 : 0;
    n = (size_t)(nl - r->buf);
    used = n + 1;
    if (n > 0 && r->buf[n - 1] == '\r')     /* tolerate nc / telnet CRLF */
        n--;
    if (n >= size)
        return -1;
    memcpy(line, r->buf, n);
    line[n] = '\0';
    memmove(r->buf, r->buf + used, r->len - used);
    r->len -= used;
    return 1;
}

int read_line(reader *r, char *line, size_t size)
{
    for (;;) {
        int got = reader_take_line(r, line, size);
        long n;

        if (got != 0)
            return got;
        n = reader_fill(r);
        if (n == 0)
            return 0;               /* peer gone: a half-sent line is dropped */
        if (n < 0)
            return -1;
    }
}

int read_exact(reader *r, char *dst, size_t n)
{
    size_t take = r->len < n ? r->len : n;

    memcpy(dst, r->buf, take);
    memmove(r->buf, r->buf + take, r->len - take);
    r->len -= take;
    while (take < n) {
        ssize_t got = read(r->fd, dst + take, n - take);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            return -1;
        take += (size_t)got;
    }
    return 0;
}

int write_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;

    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

int send_line(int fd, const char *fmt, ...)
{
    char buf[LINE_MAX_LEN];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof buf - 1 || memchr(buf, '\n', (size_t)n))
        return -1;                          /* too long, or two lines */
    buf[n++] = '\n';
    return write_all(fd, buf, (size_t)n);
}

void set_cloexec(int fd)
{
    int fl = fcntl(fd, F_GETFD);

    if (fl >= 0)
        fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
}

static void set_timeout(int fd, int opt, int seconds)
{
    struct timeval tv;

    tv.tv_sec = seconds;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, opt, &tv, sizeof tv);
}

void set_recv_timeout(int fd, int seconds) { set_timeout(fd, SO_RCVTIMEO, seconds); }
void set_send_timeout(int fd, int seconds) { set_timeout(fd, SO_SNDTIMEO, seconds); }

int tcp_connect(const char *host, const char *port)
{
    struct addrinfo hints, *res, *ai;
    int fd = -1;

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0)
        return -1;
    for (ai = res; ai != NULL; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0)
            continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0)
            break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd >= 0)
        set_cloexec(fd);
    return fd;
}

int tcp_listen(int port)
{
    struct sockaddr_in addr;
    int one = 1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (fd < 0)
        return -1;
    set_cloexec(fd);
    /* a restarted server binds at once despite TIME_WAIT */
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((unsigned short)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(fd, 64) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

const char *state_text(jstate st, int code, char *buf, size_t size)
{
    switch (st) {
    case ST_QUEUED:    snprintf(buf, size, "QUEUED"); break;
    case ST_RUNNING:   snprintf(buf, size, "RUNNING"); break;
    case ST_DONE:      snprintf(buf, size, "DONE %d", code); break;
    case ST_CANCELLED: snprintf(buf, size, "CANCELLED"); break;
    case ST_KILLED:
        if (code == KILLED_TIMEOUT)
            snprintf(buf, size, "KILLED TIMEOUT");
        else
            snprintf(buf, size, "KILLED SIGNAL %d", code);
        break;
    default:           snprintf(buf, size, "?"); break;
    }
    return buf;
}

int parse_int(const char *s, long lo, long hi, int *out)
{
    char *end;
    long v;

    if (s == NULL || *s == '\0' || *s == ' ' || *s == '+')
        return -1;
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || *end != '\0' || v < lo || v > hi)
        return -1;
    *out = (int)v;
    return 0;
}

int state_parse(const char *text, jstate *st, int *code)
{
    *code = 0;
    if (strcmp(text, "QUEUED") == 0)    { *st = ST_QUEUED;    return 0; }
    if (strcmp(text, "RUNNING") == 0)   { *st = ST_RUNNING;   return 0; }
    if (strcmp(text, "CANCELLED") == 0) { *st = ST_CANCELLED; return 0; }
    if (strcmp(text, "KILLED TIMEOUT") == 0) {
        *st = ST_KILLED;
        *code = KILLED_TIMEOUT;
        return 0;
    }
    if (strncmp(text, "KILLED SIGNAL ", 14) == 0) {
        *st = ST_KILLED;
        return parse_int(text + 14, 1, 255, code);
    }
    if (strncmp(text, "DONE ", 5) == 0) {
        *st = ST_DONE;
        return parse_int(text + 5, 0, 255, code);
    }
    return -1;
}

int state_is_final(jstate st)
{
    return st == ST_DONE || st == ST_KILLED || st == ST_CANCELLED;
}
