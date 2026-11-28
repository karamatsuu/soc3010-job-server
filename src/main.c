/* main.c - daemon entry point. Wires journal path + port into server_run().
 * Usage: jobserver-daemon <journal-file> <port>
 */
#include "server.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <journal-file> <port>\n", argv[0]);
        return 2;
    }
    return server_run(argv[1], atoi(argv[2]));
}
