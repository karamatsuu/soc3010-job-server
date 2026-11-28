/* recovery.c - Track D. Journal every transition; replay on startup.
 * TODO(Track D): format each record per docs/PROTOCOL.md section 3, append
 * via journal_append() + fsync (journal.h already fsyncs). Implement apply()
 * to parse a line and mutate the job table. recovery_replay() drives startup.
 */
#include "recovery.h"
#include "journal.h"
#include "jobtable.h"
#include <stdio.h>

static int jfd = -1;

int  recovery_open(const char *path) { jfd = journal_open(path); return jfd < 0 ? -1 : 0; }
void recovery_close(void)            { /* journal fd closed on exit */ }

int journal_submit(const char *id, int priority, int nice, const char *cmd)
{ (void)id; (void)priority; (void)nice; (void)cmd; return 0; /* TODO */ }
int journal_start(const char *id, int pid, long ts)
{ (void)id; (void)pid; (void)ts; return 0; /* TODO */ }
int journal_exit(const char *id, int status, long ts)
{ (void)id; (void)status; (void)ts; return 0; /* TODO */ }
int journal_cancel(const char *id, long ts)
{ (void)id; (void)ts; return 0; /* TODO */ }

void apply(const char *line)
{
    /* TODO: switch on the first token (SUBMIT/START/EXIT/CANCEL) and replay
     * it onto the job table. This is the graded core. */
    (void)line;
}

int recovery_replay(const char *path)
{
    int r = journal_read_open(path);
    char linebuf[JOURNAL_LINE];
    int n = 0;
    while (journal_next(r, linebuf, sizeof linebuf) == 1) { apply(linebuf); n++; }
    journal_read_close(r);
    return n;
}
