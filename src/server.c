#define _POSIX_C_SOURCE 200809L

#include "server.h"
#include "jobtable.h"
#include "recovery.h"
#include "scheduler.h"

#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int write_all(int fd, const char *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

static int send_line(int fd, const char *line)
{
    size_t len = strlen(line);
    if (write_all(fd, line, len) < 0) {
        return -1;
    }
    return write_all(fd, "\n", 1);
}

static int send_end(int fd)
{
    return write_all(fd, ".\n", 2);
}

static void send_error(int fd, const char *reason)
{
    char buf[256];
    snprintf(buf, sizeof(buf), "ERR %s", reason);
    send_line(fd, buf);
    send_end(fd);
}

static ssize_t read_line(int fd, char *buf, size_t cap)
{
    size_t len = 0;
    while (len + 1 < cap) {
        char c;
        ssize_t n = read(fd, &c, 1);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return len == 0 ? 0 : (ssize_t)len;
        }
        if (c == '\n') {
            break;
        }
        if (c != '\r') {
            buf[len++] = c;
        }
    }
    buf[len] = '\0';
    return (ssize_t)len;
}

static const char *skip_spaces(const char *s)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    return s;
}

static int parse_int(const char **cursor, int *out)
{
    const char *p = skip_spaces(*cursor);
    if (*p == '\0') {
        return -1;
    }
    errno = 0;
    char *end = NULL;
    long val = strtol(p, &end, 10);
    if (errno == ERANGE || end == p || val < INT_MIN || val > INT_MAX) {
        return -1;
    }
    if (*end != ' ' && *end != '\t' && *end != '\0') {
        return -1;
    }
    *out = (int)val;
    *cursor = end;
    return 0;
}

static int parse_token(const char *s, char *out, size_t cap)
{
    const char *p = skip_spaces(s);
    if (*p == '\0') {
        return -1;
    }
    size_t len = 0;
    while (p[len] != '\0' && p[len] != ' ' && p[len] != '\t') {
        if (len + 1 >= cap) {
            return -1;
        }
        out[len] = p[len];
        len++;
    }
    out[len] = '\0';
    if (*skip_spaces(p + len) != '\0') {
        return -1;
    }
    return 0;
}

static void handle_submit(int fd, const char *args)
{
    const char *p = args;
    int priority = 0;
    int nice_val = 0;

    if (parse_int(&p, &priority) < 0 || parse_int(&p, &nice_val) < 0) {
        send_error(fd, "invalid arguments");
        return;
    }

    const char *cmd = skip_spaces(p);
    if (*cmd == '\0' || strlen(cmd) >= 3072) {
        send_error(fd, "invalid command");
        return;
    }

    char id[32];
    jobtable_new_id(id);

    if (journal_submit(id, priority, nice_val, cmd) < 0) {
        send_error(fd, "journal failed");
        return;
    }

    if (jobtable_insert(id, priority, nice_val, cmd, (long)time(NULL)) == NULL) {
        send_error(fd, "jobtable full");
        return;
    }

    scheduler_notify(id);

    char resp[64];
    snprintf(resp, sizeof(resp), "OK %s", id);
    send_line(fd, resp);
    send_end(fd);
}

static void handle_status(int fd, const char *args)
{
    char id[32];
    if (parse_token(args, id, sizeof(id)) < 0) {
        send_error(fd, "invalid job id");
        return;
    }

    Job *job = jobtable_find(id);
    if (job == NULL) {
        send_error(fd, "not found");
        return;
    }

    char resp[128];
    if (job->state == JOB_DONE || job->state == JOB_FAILED) {
        snprintf(resp, sizeof(resp), "STATUS %s %s %d",
                 job->id, job_state_name(job->state), job->exit_status);
    } else {
        snprintf(resp, sizeof(resp), "STATUS %s %s",
                 job->id, job_state_name(job->state));
    }
    send_line(fd, resp);
    send_end(fd);
}

static int list_job_cb(const Job *job, void *ctx)
{
    int fd = *(int *)ctx;
    char line[3200];
    snprintf(line, sizeof(line), "JOB %s %s %d %d %s",
             job->id, job_state_name(job->state),
             job->priority, job->nice, job->cmd);
    if (send_line(fd, line) < 0) {
        return 1;
    }
    return 0;
}

static void handle_list(int fd, const char *args)
{
    if (*skip_spaces(args) != '\0') {
        send_error(fd, "unexpected arguments");
        return;
    }
    jobtable_foreach(list_job_cb, &fd);
    send_end(fd);
}

static void handle_cancel(int fd, const char *args)
{
    char id[32];
    if (parse_token(args, id, sizeof(id)) < 0) {
        send_error(fd, "invalid job id");
        return;
    }

    Job *job = jobtable_find(id);
    if (job == NULL) {
        send_error(fd, "not found");
        return;
    }

    if (job->state == JOB_DONE || job->state == JOB_FAILED || job->state == JOB_CANCELLED) {
        send_error(fd, "already finished");
        return;
    }

    pid_t pid = job->pid;
    job_state prev_state = job->state;

    if (journal_cancel(id, (long)time(NULL)) < 0) {
        send_error(fd, "journal failed");
        return;
    }

    if (jobtable_set_state(id, JOB_CANCELLED) < 0) {
        send_error(fd, "cannot cancel");
        return;
    }

    if (prev_state == JOB_RUNNING && pid > 0) {
        kill(pid, SIGTERM);
    }

    char resp[64];
    snprintf(resp, sizeof(resp), "OK %s", id);
    send_line(fd, resp);
    send_end(fd);
}

static void handle_shutdown(int fd, const char *args, int *running)
{
    if (*skip_spaces(args) != '\0') {
        send_error(fd, "unexpected arguments");
        return;
    }
    *running = 0;
    send_line(fd, "OK");
    send_end(fd);
}

static void dispatch_request(int fd, const char *line, int *running)
{
    const char *p = skip_spaces(line);
    if (*p == '\0') {
        send_error(fd, "empty command");
        return;
    }
    if (strncmp(p, "SUBMIT", 6) == 0 && (p[6] == ' ' || p[6] == '\t' || p[6] == '\0')) {
        handle_submit(fd, p + 6);
        return;
    }
    if (strncmp(p, "STATUS", 6) == 0 && (p[6] == ' ' || p[6] == '\t' || p[6] == '\0')) {
        handle_status(fd, p + 6);
        return;
    }
    if (strncmp(p, "LIST", 4) == 0 && (p[4] == ' ' || p[4] == '\t' || p[4] == '\0')) {
        handle_list(fd, p + 4);
        return;
    }
    if (strncmp(p, "CANCEL", 6) == 0 && (p[6] == ' ' || p[6] == '\t' || p[6] == '\0')) {
        handle_cancel(fd, p + 6);
        return;
    }
    if (strncmp(p, "SHUTDOWN", 8) == 0 && (p[8] == ' ' || p[8] == '\t' || p[8] == '\0')) {
        handle_shutdown(fd, p + 8, running);
        return;
    }
    send_error(fd, "unknown command");
}

static void handle_client(int fd, int *running)
{
    char line[4096];
    while (*running) {
        ssize_t n = read_line(fd, line, sizeof(line));
        if (n <= 0) {
            break;
        }
        dispatch_request(fd, line, running);
    }
}

static int create_listener(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    if (listen(fd, 16) < 0) {
        close(fd);
        return -1;
    }

    return fd;
}

int server_run(const char *journal_path, int port)
{
    signal(SIGPIPE, SIG_IGN);

    if (jobtable_init() < 0) {
        return 1;
    }
    recovery_replay(journal_path);
    if (recovery_open(journal_path) < 0) {
        jobtable_destroy();
        return 1;
    }
    if (scheduler_start(4) < 0) {
        recovery_close();
        jobtable_destroy();
        return 1;
    }

    int listen_fd = create_listener(port);
    if (listen_fd < 0) {
        scheduler_stop();
        recovery_close();
        jobtable_destroy();
        return 1;
    }

    int running = 1;
    while (running) {
        int client_fd = accept(listen_fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        handle_client(client_fd, &running);
        close(client_fd);
    }

    close(listen_fd);
    scheduler_stop();
    recovery_close();
    jobtable_destroy();
    return 0;
}
