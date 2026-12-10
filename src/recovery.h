/* recovery.h - the journal (jobs.log via the given journal.h). */
#ifndef RECOVERY_H
#define RECOVERY_H

#include "jobtable.h"

/* replay, open for appending, RUNNING -> QUEUED */
int recovery_start(const char *path);

/* journal_append first, then apply(); -1 means nothing changed */
int record(const char *line);
int record_submit(int timeout, int priority, const char *cmd, Job **out);
int record_state(Job *j, jstate st, int code);

#endif
