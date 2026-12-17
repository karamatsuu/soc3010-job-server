/* client.c - ./client <host> <port> submit "<cmd>" <timeout> [priority]
 *                                    | status <id> | cancel <id> | fetch <id>
 * Exit: 0 ok, 1 finished/not finished, 2 unknown id, 3 cannot connect,
 *       4 protocol error, 64 usage. Only the contract's text goes to stdout.
 */
#include "proto.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define EXIT_FINISHED  1
#define EXIT_UNKNOWN   2
#define EXIT_CONNECT   3
#define EXIT_PROTOCOL  4
#define EXIT_USAGE     64

static void usage(void)
{
    fprintf(stderr,
        "usage: client <server-host> <server-port> submit \"<command>\" <timeout> [priority]\n"
        "       client <server-host> <server-port> status|cancel|fetch <id>\n");
    exit(EXIT_USAGE);
}

static int id_fits_wire(const char *id)
{
    size_t n = strlen(id);

    if (n == 0 || n > 64)
        return 0;
    for (; *id; id++)
        if ((unsigned char)*id <= ' ' || *id == 0x7f)
            return 0;
    return 1;
}

static int protocol_error(const char *what)
{
    fprintf(stderr, "client: %s\n", what);
    return EXIT_PROTOCOL;
}

static int unknown(const char *id)
{
    printf("%s UNKNOWN\n", id);
    return EXIT_UNKNOWN;
}

static int do_submit(int fd, reader *r, int argc, char **argv)
{
    char line[LINE_MAX_LEN];
    const char *cmd;
    int timeout, priority = 0;

    if (argc < 2 || argc > 3)
        usage();
    cmd = argv[0];
    if (*cmd == '\0' || strlen(cmd) > CMD_MAX_LEN || strpbrk(cmd, "\r\n")) {
        fprintf(stderr, "client: the command must be one non-empty line of at "
                        "most %d bytes\n", CMD_MAX_LEN);
        return EXIT_USAGE;
    }
    if (parse_int(argv[1], 1, 86400 * 365, &timeout) != 0) {
        fprintf(stderr, "client: timeout must be whole seconds, at least 1\n");
        return EXIT_USAGE;
    }
    if (argc == 3 && parse_int(argv[2], 0, 9, &priority) != 0) {
        fprintf(stderr, "client: priority must be an integer 0-9\n");
        return EXIT_USAGE;
    }

    if (send_line(fd, "SUBMIT %d %d %s", timeout, priority, cmd) != 0)
        return protocol_error("could not send the request");
    if (read_line(r, line, sizeof line) != 1)
        return protocol_error("the server hung up before answering");
    if (strncmp(line, "OK ", 3) == 0 && id_fits_wire(line + 3)) {
        printf("%s\n", line + 3);               /* the id, alone */
        return 0;
    }
    if (strncmp(line, "ERR ", 4) == 0) {
        fprintf(stderr, "client: server refused: %s\n", line + 4);
        return EXIT_PROTOCOL;
    }
    return protocol_error("unexpected answer to SUBMIT");
}

static int do_id_verb(int fd, reader *r, const char *verb, const char *id)
{
    char line[LINE_MAX_LEN], expect[128];
    size_t elen;

    if (!id_fits_wire(id))
        return unknown(id);
    if (send_line(fd, "%s %s", verb, id) != 0)
        return protocol_error("could not send the request");
    if (read_line(r, line, sizeof line) != 1)
        return protocol_error("the server hung up before answering");

    if (strncmp(line, "UNKNOWN ", 8) == 0)
        return unknown(id);
    if (strncmp(line, "ERR ", 4) == 0) {
        fprintf(stderr, "client: server refused: %s\n", line + 4);
        return EXIT_PROTOCOL;
    }

    snprintf(expect, sizeof expect, "STATE %s ", id);
    elen = strlen(expect);
    if (strcmp(verb, "STATUS") == 0 && strncmp(line, expect, elen) == 0) {
        printf("%s %s\n", id, line + elen);
        return 0;
    }

    if (strcmp(verb, "CANCEL") == 0) {
        snprintf(expect, sizeof expect, "CANCELLED %s", id);
        if (strcmp(line, expect) == 0) {
            printf("%s CANCELLED\n", id);
            return 0;
        }
        snprintf(expect, sizeof expect, "FINISHED %s", id);
        if (strcmp(line, expect) == 0) {
            printf("%s ALREADY FINISHED\n", id);
            return EXIT_FINISHED;
        }
    }

    if (strcmp(verb, "FETCH") == 0) {
        int len;
        char *buf;

        snprintf(expect, sizeof expect, "NOTFINISHED %s", id);
        if (strcmp(line, expect) == 0) {
            fprintf(stderr, "%s NOT FINISHED\n", id);   /* stdout stays empty */
            return EXIT_FINISHED;
        }
        snprintf(expect, sizeof expect, "OUTPUT %s ", id);
        elen = strlen(expect);
        if (strncmp(line, expect, elen) == 0 &&
            parse_int(line + elen, 0, OUTPUT_LIMIT, &len) == 0) {
            buf = malloc(len > 0 ? (size_t)len : 1);
            if (buf == NULL)
                return protocol_error("out of memory");
            if (read_exact(r, buf, (size_t)len) != 0) {
                free(buf);
                return protocol_error("the output was cut short");
            }
            fflush(stdout);
            if (write_all(STDOUT_FILENO, buf, (size_t)len) != 0) {
                free(buf);
                return protocol_error("cannot write to standard output");
            }
            free(buf);
            return 0;
        }
    }
    return protocol_error("unexpected answer from the server");
}

int main(int argc, char **argv)
{
    const char *host, *port, *verb;
    reader r;
    int fd, rc, portnum;

    if (argc < 4)
        usage();
    host = argv[1];
    port = argv[2];
    verb = argv[3];
    if (parse_int(port, 1, 65535, &portnum) != 0)
        usage();
    if (strcmp(verb, "submit") != 0 && strcmp(verb, "status") != 0 &&
        strcmp(verb, "cancel") != 0 && strcmp(verb, "fetch") != 0)
        usage();
    if (strcmp(verb, "submit") != 0 && argc != 5)
        usage();

    /* A peer that closes before our first write is a protocol error. */
    signal(SIGPIPE, SIG_IGN);
    fd = tcp_connect(host, port);
    if (fd < 0) {
        fprintf(stderr, "client: cannot connect to %s:%s\n", host, port);
        return EXIT_CONNECT;
    }
    set_recv_timeout(fd, 30);
    reader_init(&r, fd);

    if (strcmp(verb, "submit") == 0)
        rc = do_submit(fd, &r, argc - 4, argv + 4);
    else if (strcmp(verb, "status") == 0)
        rc = do_id_verb(fd, &r, "STATUS", argv[4]);
    else if (strcmp(verb, "cancel") == 0)
        rc = do_id_verb(fd, &r, "CANCEL", argv[4]);
    else
        rc = do_id_verb(fd, &r, "FETCH", argv[4]);

    close(fd);
    fflush(stdout);
    return rc;
}
