/* recovery.c - Track D. Journal every transition; replay on startup.
 *
 * Writing: journal_submit/start/exit/cancel format one record per
 * docs/PROTOCOL.md section 3 and hand it to journal_append(), which writes it
 * with one write() and fsyncs it before returning. Callers act only after a
 * 0 return (write-ahead).
 *
 * Reading: apply() parses one record and replays it onto the job table through
 * the table's own state machine (jobtable_set_state), so replay can only take
 * the same legal steps the live server took. Records are applied in journal
 * order; the journal is the source of truth.
 *
 * Recovery policy for jobs left RUNNING (the server died while they ran): they
 * are marked FAILED with exit_status RECOVERY_EXIT_LOST (-1), and that is
 * journaled as an ordinary EXIT record, so the table still equals the journal.
 * They are not re-queued: the command may already have had side effects, and
 * the state machine has no RUNNING -> QUEUED step. The old child is not killed
 * either: it is no longer our child and its pid may have been reused.
 */
#define _POSIX_C_SOURCE 200809L

#include "recovery.h"
#include "journal.h"
#include "jobtable.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ID_MAX   ((int)sizeof(((Job *)0)->id))    /* 32, with the '\0'   */
#define CMD_MAX  ((int)sizeof(((Job *)0)->cmd))   /* 3072, with the '\0' */

static int             jfd = -1;
static pthread_mutex_t jlock = PTHREAD_MUTEX_INITIALIZER;

/* ------------------------------------------------------------------ writing */

/* An id is one token: non-empty, fits Job.id, no blanks or control chars. */
static int valid_id(const char *id)
{
    size_t n;

    if (id == NULL)
        return 0;
    n = strlen(id);
    if (n == 0 || n >= (size_t)ID_MAX)
        return 0;
    for (; *id; id++)
        if ((unsigned char)*id <= ' ' || *id == 0x7f)
            return 0;
    return 1;
}

static int append_record(const char *line)
{
    int rc;

    pthread_mutex_lock(&jlock);
    rc = jfd < 0 ? -1 : journal_append(jfd, line);
    pthread_mutex_unlock(&jlock);
    return rc;
}

int journal_submit(const char *id, int priority, int nice, const char *cmd)
{
    char line[JOURNAL_LINE];
    size_t n;
    int len;

    if (!valid_id(id) || cmd == NULL)
        return -1;
    n = strlen(cmd);
    if (n == 0 || n >= (size_t)CMD_MAX || strchr(cmd, '\n') != NULL)
        return -1;
    len = snprintf(line, sizeof line, "SUBMIT %s %d %d %s",
                   id, priority, nice, cmd);
    if (len < 0 || len >= (int)sizeof line)
        return -1;
    return append_record(line);
}

int journal_start(const char *id, int pid, long start_ts)
{
    char line[JOURNAL_LINE];

    if (!valid_id(id) || pid <= 0)
        return -1;
    snprintf(line, sizeof line, "START %s %d %ld", id, pid, start_ts);
    return append_record(line);
}

int journal_exit(const char *id, int exit_status, long end_ts)
{
    char line[JOURNAL_LINE];

    if (!valid_id(id))
        return -1;
    snprintf(line, sizeof line, "EXIT %s %d %ld", id, exit_status, end_ts);
    return append_record(line);
}

int journal_cancel(const char *id, long ts)
{
    char line[JOURNAL_LINE];

    if (!valid_id(id))
        return -1;
    snprintf(line, sizeof line, "CANCEL %s %ld", id, ts);
    return append_record(line);
}

/* ------------------------------------------------------------------ parsing */

/* The writers above put exactly one space between fields, and SUBMIT's cmd is
 * everything after the space that follows <nice>, kept byte for byte. The
 * parser is just as strict, so a record reads back exactly as it was written
 * and anything else is rejected instead of being guessed at. */

/* Copy the token at *p (up to the next ' ' or the end) into out, and move *p
 * past it and past one following space. Returns 0, or -1 if the token is
 * empty or does not fit. */
static int take_token(const char **p, char *out, size_t cap)
{
    const char *s = *p;
    size_t n = strcspn(s, " ");

    if (n == 0 || n >= cap)
        return -1;
    memcpy(out, s, n);
    out[n] = '\0';
    s += n;
    if (*s == ' ')
        s++;
    *p = s;
    return 0;
}

static int to_long(const char *tok, long *out)
{
    char *end;
    long v;

    errno = 0;
    v = strtol(tok, &end, 10);
    if (errno != 0 || end == tok || *end != '\0')
        return -1;
    *out = v;
    return 0;
}

static int to_int(const char *tok, int *out)
{
    long v;

    if (to_long(tok, &v) < 0 || v < INT_MIN || v > INT_MAX)
        return -1;
    *out = (int)v;
    return 0;
}

/* ----------------------------------------------------------------- applying */

static int reject(const char **why, const char *reason)
{
    *why = reason;
    return -1;
}

/* Move job id to state next through the table's state machine. */
static int transition(const char *id, job_state next, Job **job,
                      const char **why)
{
    *job = jobtable_find(id);
    if (*job == NULL)
        return reject(why, "unknown job id");
    if (jobtable_set_state(id, next) < 0)
        return reject(why, "illegal state transition");
    return 0;
}

/* Replay one record. Returns 0 if it changed the table, -1 (and a reason in
 * *why) if it was skipped. A skipped record changes nothing at all. */
static int apply_record(const char *line, const char **why)
{
    char verb[8], id[ID_MAX], a[32], b[32], c[32];
    const char *p = line;
    Job *job;
    int prio, nice, pid, status;
    long ts;

    if (line == NULL || take_token(&p, verb, sizeof verb) < 0)
        return reject(why, "empty or unknown record");

    if (strcmp(verb, "SUBMIT") == 0) {
        /* SUBMIT <jobid> <priority> <nice> <cmd...> */
        if (take_token(&p, id, sizeof id) < 0 || !valid_id(id) ||
            take_token(&p, a, sizeof a) < 0 || to_int(a, &prio) < 0 ||
            take_token(&p, b, sizeof b) < 0 || to_int(b, &nice) < 0)
            return reject(why, "malformed SUBMIT");
        if (*p == '\0' || strlen(p) >= (size_t)CMD_MAX)
            return reject(why, "SUBMIT with empty or oversized cmd");
        if (jobtable_find(id) != NULL)
            return reject(why, "duplicate SUBMIT for an existing job id");
        /* The record has no submit time; 0 means "not known". */
        if (jobtable_insert(id, prio, nice, p, 0) == NULL)
            return reject(why, "job table refused the insert");
        return 0;
    }

    /* The other verbs have a fixed number of fields and nothing after them. */
    if (take_token(&p, id, sizeof id) < 0 || !valid_id(id))
        return reject(why, "malformed job id");

    if (strcmp(verb, "START") == 0) {
        /* START <jobid> <pid> <start_ts>: QUEUED -> RUNNING */
        if (take_token(&p, a, sizeof a) < 0 || to_int(a, &pid) < 0 ||
            pid <= 0 ||
            take_token(&p, b, sizeof b) < 0 || to_long(b, &ts) < 0 ||
            *p != '\0')
            return reject(why, "malformed START");
        if (transition(id, JOB_RUNNING, &job, why) < 0)
            return -1;
        job->pid = pid;
        job->start_ts = ts;
        return 0;
    }

    if (strcmp(verb, "EXIT") == 0) {
        /* EXIT <jobid> <exit_status> <end_ts>: RUNNING -> DONE / FAILED */
        if (take_token(&p, a, sizeof a) < 0 || to_int(a, &status) < 0 ||
            take_token(&p, b, sizeof b) < 0 || to_long(b, &ts) < 0 ||
            *p != '\0')
            return reject(why, "malformed EXIT");
        if (transition(id, status == 0 ? JOB_DONE : JOB_FAILED, &job, why) < 0)
            return -1;
        job->exit_status = status;
        job->end_ts = ts;
        return 0;
    }

    if (strcmp(verb, "CANCEL") == 0) {
        /* CANCEL <jobid> <ts>: QUEUED / RUNNING -> CANCELLED */
        if (take_token(&p, c, sizeof c) < 0 || to_long(c, &ts) < 0 ||
            *p != '\0')
            return reject(why, "malformed CANCEL");
        if (transition(id, JOB_CANCELLED, &job, why) < 0)
            return -1;
        job->end_ts = ts;
        return 0;
    }

    return reject(why, "unknown verb");
}

void apply(const char *line)
{
    const char *why = NULL;

    if (apply_record(line, &why) < 0)
        fprintf(stderr, "recovery: skipped journal record (%s): %.200s\n",
                why, line ? line : "(null)");
}

int recovery_replay(const char *path)
{
    int r = journal_read_open(path);
    char linebuf[JOURNAL_LINE];
    const char *why;
    int lineno = 0, applied = 0;

    if (r < 0)
        return 0;                        /* first start: no journal yet */
    while (journal_next(r, linebuf, sizeof linebuf) == 1) {
        lineno++;
        if (apply_record(linebuf, &why) == 0)
            applied++;
        else
            fprintf(stderr, "recovery: %s:%d: skipped (%s): %.200s\n",
                    path, lineno, why, linebuf);
    }
    journal_read_close(r);
    if (applied != lineno)
        fprintf(stderr, "recovery: replayed %d of %d records\n",
                applied, lineno);
    return applied;
}

/* ------------------------------------------------------- open: orphan jobs */

typedef struct {
    char (*ids)[ID_MAX];
    size_t n, cap;
    int    oom;
} idlist;

/* jobtable_foreach holds the table lock: only copy ids here. */
static int collect_running(const Job *job, void *ctx)
{
    idlist *l = ctx;

    if (job->state != JOB_RUNNING)
        return 0;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 16;
        void *ids = realloc(l->ids, cap * sizeof *l->ids);
        if (ids == NULL) {
            l->oom = 1;
            return 1;
        }
        l->ids = ids;
        l->cap = cap;
    }
    memcpy(l->ids[l->n++], job->id, ID_MAX);
    return 0;
}

/* Close out every job the replayed table has RUNNING: journal the EXIT first,
 * then apply that very record, as for any other state change. */
static int fail_orphans(void)
{
    idlist l = { NULL, 0, 0, 0 };
    char line[JOURNAL_LINE];
    long now = (long)time(NULL);
    const char *why;
    int rc = 0;

    jobtable_foreach(collect_running, &l);
    if (l.oom)
        rc = -1;
    for (size_t i = 0; rc == 0 && i < l.n; i++) {
        snprintf(line, sizeof line, "EXIT %s %d %ld",
                 l.ids[i], RECOVERY_EXIT_LOST, now);
        if (append_record(line) < 0) {
            rc = -1;
            break;
        }
        if (apply_record(line, &why) < 0)
            fprintf(stderr, "recovery: %s: %s\n", l.ids[i], why);
        else
            fprintf(stderr, "recovery: job %s was running when the server "
                    "stopped; marked FAILED (exit %d)\n",
                    l.ids[i], RECOVERY_EXIT_LOST);
    }
    free(l.ids);
    return rc;
}

int recovery_open(const char *path)
{
    int fd = journal_open(path);

    if (fd < 0)
        return -1;
    pthread_mutex_lock(&jlock);
    if (jfd >= 0)
        close(jfd);
    jfd = fd;
    pthread_mutex_unlock(&jlock);

    if (fail_orphans() < 0) {
        recovery_close();
        return -1;
    }
    return 0;
}

void recovery_close(void)
{
    pthread_mutex_lock(&jlock);
    if (jfd >= 0)
        close(jfd);
    jfd = -1;
    pthread_mutex_unlock(&jlock);
}
