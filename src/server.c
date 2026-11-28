/* server.c - Track A. Accept loop, protocol parsing, dispatch.
 * TODO(Track A): create listening socket on `port`, call recovery_replay()
 * once at startup, then accept connections and handle one request per line
 * per docs/PROTOCOL.md section 2 (SUBMIT/STATUS/LIST/CANCEL/SHUTDOWN).
 */
#include "server.h"
#include "jobtable.h"
#include "scheduler.h"
#include "recovery.h"

int server_run(const char *journal_path, int port)
{
    (void)port;
    jobtable_init();
    recovery_replay(journal_path);   /* rebuild state from the journal */
    recovery_open(journal_path);     /* switch to the write handle     */
    /* TODO: socket(), bind(), listen(), accept() loop + dispatch. */
    return 0;
}
