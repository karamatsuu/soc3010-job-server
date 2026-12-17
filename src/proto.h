/* proto.h - wire format shared by server, worker and client (docs/PROTOCOL.md). */
#ifndef PROTO_H
#define PROTO_H

#include <stddef.h>

#ifndef TEAM
#define TEAM 11                     /* ids are T<TEAM>-<n>; set in Makefile */
#endif

#define LINE_MAX_LEN  4096
#define CMD_MAX_LEN   3900
#define OUTPUT_LIMIT  (1024 * 1024) /* output kept per job: first 1 MiB */

/* one read() is not one line: input goes through this buffer */
typedef struct {
    int    fd;
    size_t len;
    char   buf[LINE_MAX_LEN];
} reader;

void reader_init(reader *r, int fd);
long reader_fill(reader *r);                                /* one read() */
int  reader_take_line(reader *r, char *line, size_t size);  /* 1 line, 0 none yet, -1 too long */
int  read_line(reader *r, char *line, size_t size);         /* 1 line, 0 EOF, -1 error */
int  read_exact(reader *r, char *dst, size_t n);            /* 0 / -1 */

int  write_all(int fd, const void *buf, size_t n);
int  send_line(int fd, const char *fmt, ...)                /* adds '\n', retries short writes */
    __attribute__((format(printf, 2, 3)));

int  tcp_connect(const char *host, const char *port);
int  tcp_listen(int port);
void set_cloexec(int fd);
void set_recv_timeout(int fd, int seconds);                 /* 0 = forever */
void set_send_timeout(int fd, int seconds);

typedef enum {
    ST_QUEUED,
    ST_RUNNING,
    ST_DONE,        /* code = exit code */
    ST_KILLED,      /* code = KILLED_TIMEOUT or the signal number */
    ST_CANCELLED
} jstate;

#define KILLED_TIMEOUT 0

/* "DONE 3", "KILLED TIMEOUT", "KILLED SIGNAL 9", ... and back */
const char *state_text(jstate st, int code, char *buf, size_t size);
int  state_parse(const char *text, jstate *st, int *code);
int  state_is_final(jstate st);
int  parse_int(const char *s, long lo, long hi, int *out);

#endif
