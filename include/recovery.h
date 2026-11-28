/* recovery.h - journal every state change, and replay on startup.
 * Owner: Track D. Uses include/journal.h (given, unchanged).
 * See docs/PROTOCOL.md section 3 for the journal grammar.
 */
#ifndef RECOVERY_H
#define RECOVERY_H

/* Open the journal for writing (wraps journal_open). Returns 0 / -1. */
int  recovery_open(const char *path);
void recovery_close(void);

/* Append + fsync one record. Call BEFORE acting (write-ahead). Returns 0/-1. */
int  journal_submit(const char *id, int priority, int nice, const char *cmd);
int  journal_start(const char *id, int pid, long start_ts);
int  journal_exit(const char *id, int exit_status, long end_ts);
int  journal_cancel(const char *id, long ts);

/* Replay one journal line onto the job table. Called for every line at
 * startup. This is the heart of crash recovery. */
void apply(const char *line);

/* Convenience: open path read-side, apply() every line, close. Returns the
 * number of records replayed. */
int  recovery_replay(const char *path);

#endif
