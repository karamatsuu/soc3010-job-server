/* jobtable.c - Track B. In-memory job table + state machine.
 *
 * Thread-safe store of Job records keyed by job id (chained hash table under a
 * single mutex). Pointers returned by jobtable_insert/jobtable_find stay valid
 * for the life of the table (jobs are never removed), so callers may hold them.
 *
 * Recovery-safe id generation: jobtable_new_id() hands out T<seq>-0 ids, and
 * jobtable_insert() bumps the sequence past any explicit id it is given, so ids
 * replayed from the journal at startup never collide with ids minted after.
 *
 * See include/jobtable.h and docs/PROTOCOL.md section 1.
 */
#include "jobtable.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NBUCKETS 1024

typedef struct node {
    Job          job;
    struct node *next;
} node;

static node           *buckets[NBUCKETS];
static pthread_mutex_t  lock = PTHREAD_MUTEX_INITIALIZER;
static long             next_seq = 1;
static int             initialized = 0;

/* ---- helpers (call with lock held) ---- */

static unsigned hash(const char *s)
{
    unsigned h = 2166136261u;            /* FNV-1a */
    for (; *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; }
    return h & (NBUCKETS - 1);
}

static node *find_node(const char *id)
{
    for (node *n = buckets[hash(id)]; n; n = n->next)
        if (strcmp(n->job.id, id) == 0)
            return n;
    return NULL;
}

/* Keep the id generator ahead of any explicitly inserted id of the form
 * "T<number>-...". Safe to call with a non-matching id (no effect). */
static void bump_seq_past(const char *id)
{
    if (id[0] != 'T') return;
    char *end;
    long v = strtol(id + 1, &end, 10);
    if (end != id + 1 && v >= next_seq)
        next_seq = v + 1;
}

/* Is QUEUED/RUNNING/... -> next a legal transition? */
static int legal_transition(job_state cur, job_state next)
{
    switch (cur) {
    case JOB_QUEUED:  return next == JOB_RUNNING || next == JOB_CANCELLED;
    case JOB_RUNNING: return next == JOB_DONE || next == JOB_FAILED ||
                             next == JOB_CANCELLED;
    default:          return 0;          /* DONE/FAILED/CANCELLED are terminal */
    }
}

/* ---- public API ---- */

const char *job_state_name(job_state s)
{
    switch (s) {
    case JOB_QUEUED:    return "QUEUED";
    case JOB_RUNNING:   return "RUNNING";
    case JOB_DONE:      return "DONE";
    case JOB_FAILED:    return "FAILED";
    case JOB_CANCELLED: return "CANCELLED";
    default:            return "UNKNOWN";
    }
}

int jobtable_init(void)
{
    pthread_mutex_lock(&lock);
    memset(buckets, 0, sizeof buckets);
    next_seq = 1;
    initialized = 1;
    pthread_mutex_unlock(&lock);
    return 0;
}

void jobtable_destroy(void)
{
    pthread_mutex_lock(&lock);
    for (int i = 0; i < NBUCKETS; i++) {
        node *n = buckets[i];
        while (n) { node *nx = n->next; free(n); n = nx; }
        buckets[i] = NULL;
    }
    initialized = 0;
    pthread_mutex_unlock(&lock);
}

void jobtable_new_id(char *out)
{
    pthread_mutex_lock(&lock);
    long seq = next_seq++;
    pthread_mutex_unlock(&lock);
    snprintf(out, 32, "T%ld-0", seq);
}

Job *jobtable_insert(const char *id, int priority, int nice,
                     const char *cmd, long submit_ts)
{
    if (!id || !cmd) return NULL;

    pthread_mutex_lock(&lock);

    node *existing = find_node(id);
    if (existing) {                      /* duplicate id (e.g. replayed): idempotent */
        pthread_mutex_unlock(&lock);
        return &existing->job;
    }

    node *n = calloc(1, sizeof *n);
    if (!n) { pthread_mutex_unlock(&lock); return NULL; }

    snprintf(n->job.id,  sizeof n->job.id,  "%s", id);
    snprintf(n->job.cmd, sizeof n->job.cmd, "%s", cmd);
    n->job.priority    = priority;
    n->job.nice        = nice;
    n->job.state       = JOB_QUEUED;
    n->job.pid         = 0;
    n->job.exit_status = 0;
    n->job.submit_ts   = submit_ts;
    n->job.start_ts    = 0;
    n->job.end_ts      = 0;

    unsigned b = hash(id);
    n->next = buckets[b];
    buckets[b] = n;

    bump_seq_past(id);

    pthread_mutex_unlock(&lock);
    return &n->job;
}

Job *jobtable_find(const char *id)
{
    if (!id) return NULL;
    pthread_mutex_lock(&lock);
    node *n = find_node(id);
    pthread_mutex_unlock(&lock);
    return n ? &n->job : NULL;
}

int jobtable_set_state(const char *id, job_state next)
{
    if (!id) return -1;
    pthread_mutex_lock(&lock);
    node *n = find_node(id);
    if (!n || !legal_transition(n->job.state, next)) {
        pthread_mutex_unlock(&lock);
        return -1;
    }
    n->job.state = next;
    pthread_mutex_unlock(&lock);
    return 0;
}

/* Iterates under the lock, so `cb` must NOT call back into jobtable_* (that
 * would deadlock). cb returns 0 to continue, non-zero to stop early. */
void jobtable_foreach(int (*cb)(const Job *, void *), void *ctx)
{
    if (!cb) return;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < NBUCKETS; i++)
        for (node *n = buckets[i]; n; n = n->next)
            if (cb(&n->job, ctx) != 0) { pthread_mutex_unlock(&lock); return; }
    pthread_mutex_unlock(&lock);
}
