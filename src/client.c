/* client.c - Track E. Command-line client.
 * TODO(Track E): connect to the server, send one request from argv, print the
 * response until the terminating "." line. See docs/PROTOCOL.md section 2.
 * Usage: jobserver <host:port> submit <priority> <nice> <cmd...>
 *        jobserver <host:port> list | status <id> | cancel <id> | shutdown
 */
#include <stdio.h>

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    fprintf(stderr, "client: TODO (Track E)\n");
    return 0;
}
