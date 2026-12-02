#include "server.h"
#include "jobtable.h"
#include "recovery.h"
#include "scheduler.h"

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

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
        close(client_fd);
    }

    close(listen_fd);
    scheduler_stop();
    recovery_close();
    jobtable_destroy();
    return 0;
}
