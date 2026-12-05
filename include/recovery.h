/* recovery.h - journal every state change, and replay on startup.
 * Owner: Track D. Uses include/journal.h (given, unchanged).
 * See docs/PROTOCOL.md section 3 for the journal grammar.
 *
 * Startup order (server_run already does this):
 *     jobtable_init();
 *     recovery_replay(path);   // rebuild the table from the journal
 *     recovery_open(path);     // write handle + close out jobs left RUNNING
 */
#ifndef RECOVERY_H
#define RECOVERY_H

/* exit_status written for a job the journal shows RUNNING when the server
 * restarts: the previous server died while it ran, so nobody can reap it and
 * its real status is lost. Such a job ends FAILED with this status. Real
 * statuses are never negative, so -1 cannot be confused with one. */
#define RECOVERY_EXIT_LOST (-1)

/* Open the journal for writing (wraps journal_open, which also cuts off a torn
 * last line). Call it AFTER recovery_replay(): every job the replayed table
 * still has RUNNING is closed out with an "EXIT <id> -1 <now>" record (see
 * RECOVERY_EXIT_LOST), journaled and applied like any other record.
 * Returns 0 / -1. */
int  recovery_open(const char *path);
void recovery_close(void);

/* Append + fsync one record. Call BEFORE acting (write-ahead), then make the
 * same change in the job table. They only write the journal; they never touch
 * the table. Thread-safe. Return 0 once the record is on disk, -1 if it was
 * not written (bad arguments, record too long, journal not open, I/O error):
 * on -1 do NOT act. */
int  journal_submit(const char *id, int priority, int nice, const char *cmd);
int  journal_start(const char *id, int pid, long start_ts);
int  journal_exit(const char *id, int exit_status, long end_ts);
int  journal_cancel(const char *id, long ts);

/* Replay one journal line onto the job table. Called for every line at
 * startup. This is the heart of crash recovery. A line that is malformed or
 * would be an illegal transition is skipped (with a message on stderr), so the
 * table only ever goes through legal states. */
void apply(const char *line);

/* Convenience: open path read-side, apply() every line, close. Returns the
 * number of records applied (0 when there is no journal yet). */
int  recovery_replay(const char *path);

#endif
