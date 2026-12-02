#include "server.h"
#include "jobtable.h"
#include "recovery.h"
#include "scheduler.h"

#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int write_all(int fd, const char *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n <= 0) {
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

static ssize_t read_line(int fd, char *buf, size_t cap)
{
    size_t len = 0;
    while (len + 1 < cap) {
        char c;
        ssize_t n = read(fd, &c, 1);
        if (n <= 0) {
            return len == 0 ? n : (ssize_t)len;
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

static void dispatch_request(int fd, const char *line)
{
    (void)line;
    send_line(fd, "ERR unknown command");
    send_end(fd);
}

static void handle_client(int fd)
{
    char line[4096];
    for (;;) {
        ssize_t n = read_line(fd, line, sizeof(line));
        if (n <= 0) {
            break;
        }
        dispatch_request(fd, line);
    }
}

static int create_listener(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }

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

    for (;;) {
        int client_fd = accept(listen_fd, NULL, NULL);
        if (client_fd < 0) {
            continue;
        }
        handle_client(client_fd);
        close(client_fd);
    }

    close(listen_fd);
    scheduler_stop();
    recovery_close();
    jobtable_destroy();
    return 0;
}
