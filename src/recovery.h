/* recovery.h - the journal (jobs.log via the given journal.h). */
#ifndef RECOVERY_H
#define RECOVERY_H

#include "jobtable.h"

/* Lock, replay, open for appending, RUNNING -> QUEUED. Stop on failure. */
int recovery_start(const char *path);

/* -1 rejects a request before writing. Once a write has started, any
 * failure stops the server so only replay decides the next state and ID. */
int record(const char *line);
int record_submit(int timeout, int priority, const char *cmd, Job **out);
int record_state(Job *j, jstate st, int code);

#endif
