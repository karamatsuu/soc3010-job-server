/* recovery.c - write first, then change, then answer; replay at start. */
#include "recovery.h"
#include "journal.h"

#include <stdio.h>
#include <string.h>

static int jfd = -1;

int record(const char *line)
{
    if (jfd < 0 || journal_append(jfd, line) != 0)
        return -1;                      /* not on disk: change nothing */
    if (apply(line) != 0)
        return -1;
    pthread_cond_broadcast(&table_changed);
    return 0;
}

int record_submit(int timeout, int priority, const char *cmd, Job **out)
{
    char line[JOURNAL_LINE];
    int n = job_next_n();
    int len;

    if (n > MAX_JOBS)
        return -1;
    len = snprintf(line, sizeof line, "SUBMIT T%d-%d %d %d %s",
                   TEAM, n, timeout, priority, cmd);
    if (len < 0 || len >= (int)sizeof line)
        return -1;
    if (record(line) != 0)
        return -1;
    *out = job_at(n);
    return 0;
}

int record_state(Job *j, jstate st, int code)
{
    char line[128], id[32], text[64];

    snprintf(line, sizeof line, "STATE %s %s", job_id(j, id, sizeof id),
             state_text(st, code, text, sizeof text));
    return record(line);
}

int recovery_start(const char *path)
{
    char line[JOURNAL_LINE];
    int r, n, lines = 0, skipped = 0, requeued = 0;

    r = journal_read_open(path);
    while (journal_next(r, line, sizeof line) == 1) {
        lines++;
        if (apply(line) != 0)           /* apply only: replay writes nothing */
            skipped++;
    }
    journal_read_close(r);

    jfd = journal_open(path);
    if (jfd < 0)
        return -1;

    /* RUNNING when the server died: runs again from the start */
    for (n = 1; n <= job_count(); n++) {
        Job *j = job_at(n);
        if (j != NULL && j->state == ST_RUNNING) {
            if (record_state(j, ST_QUEUED, 0) == 0)
                requeued++;
            else
                fprintf(stderr, "server: cannot journal the re-queue of "
                                "T%d-%d\n", TEAM, n);
        }
    }
    printf("server: journal %s: %d lines replayed (%d skipped), %d jobs, "
           "%d RUNNING -> QUEUED\n", path, lines, skipped, job_count(), requeued);
    return 0;
}
