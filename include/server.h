/* server.h - the listening server and request dispatch.
 * Owner: Track A. Owns the wire protocol (docs/PROTOCOL.md section 2).
 */
#ifndef SERVER_H
#define SERVER_H

/* Run the server: bind to port, replay the journal at path, accept and
 * dispatch client requests until SHUTDOWN. Returns an exit code. */
int server_run(const char *journal_path, int port);

#endif
