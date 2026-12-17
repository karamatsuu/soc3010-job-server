/* recovery.c - write first, then change, then answer; replay at start. */
#include "recovery.h"
#include "journal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>

static int jfd = -1;
static int lockfd = -1;     /* hold flock until the server exits */

int record(const char *line)
{
    if (jfd < 0)
        return -1;
    /* A failed fsync may follow a successful write. Continuing could give
     * the same ID to a different command, or orphan an active job. */
    if (journal_append(jfd, line) != 0) {
        fprintf(stderr, "server: journal append failed, stopping for replay\n");
        _exit(EXIT_FAILURE);
    }
    if (apply(line) != 0) {
        fprintf(stderr, "server: journal apply failed, stopping for replay\n");
        _exit(EXIT_FAILURE);
    }
    pthread_cond_broadcast(&table_changed);
    return 0;
}

int record_submit(int timeout, int priority, const char *cmd, Job **out)
{
    char line[JOURNAL_LINE];
    int n = job_next_n();
    int len;

    if (n > MAX_JOBS || timeout < 1 || timeout > 86400 * 365 ||
        priority < 0 || priority > 9 || !*cmd || strlen(cmd) > CMD_MAX_LEN ||
        strchr(cmd, '\n'))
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

    if (!legal_transition(j->state, st))
        return -1;
    snprintf(line, sizeof line, "STATE %s %s", job_id(j, id, sizeof id),
             state_text(st, code, text, sizeof text));
    return record(line);
}

int recovery_start(const char *path)
{
    char line[JOURNAL_LINE];
    int r = -1, n, lines = 0, skipped = 0, requeued = 0;
    struct stat sb;

    /* A second server must not requeue jobs owned by a live one. Use a
     * separate descriptor because journal_open() itself trims torn lines. */
    lockfd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NONBLOCK, 0644);
    if (lockfd < 0)
        return -1;
    if (fstat(lockfd, &sb) < 0 || flock(lockfd, LOCK_EX | LOCK_NB) < 0)
        goto fail;
    if (!S_ISREG(sb.st_mode)) {
        errno = EINVAL;
        goto fail;
    }

    r = journal_read_open(path);
    if (r < 0)
        goto fail;
    for (;;) {
        int rc;

        /* The supplied reader returns 0 for both EOF and a read error. */
        errno = 0;
        if (journal_next(r, line, sizeof line) == 0) {
            if (errno)
                goto fail;
            break;
        }
        lines++;
        rc = apply(line);                /* no writes during replay */
        if (rc == APPLY_NOMEM) {
            errno = ENOMEM;
            goto fail;
        }
        if (rc != 0)
            skipped++;
    }
    journal_read_close(r);
    r = -1;

    jfd = journal_open(path);
    if (jfd < 0)
        goto fail;

    /* RUNNING when the server died: runs again from the start */
    for (n = 1; n <= job_count(); n++) {
        Job *j = job_at(n);
        if (j != NULL && j->state == ST_RUNNING) {
            if (record_state(j, ST_QUEUED, 0) != 0) {
                errno = EIO;
                goto fail;
            }
            requeued++;
        }
    }
    printf("server: journal %s: %d lines replayed (%d skipped), %d jobs, "
           "%d RUNNING -> QUEUED\n", path, lines, skipped, job_count(), requeued);
    return 0;

fail:
    {
        int saved = errno;
        journal_read_close(r);
        if (jfd >= 0)
            close(jfd);
        close(lockfd);
        jfd = lockfd = -1;
        errno = saved;
        return -1;
    }
}
