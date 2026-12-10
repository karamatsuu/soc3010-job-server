/* jobtable.c - jobs[n] for id T<TEAM>-<n>, changed only by apply().
 *     SUBMIT T11-7 10 0 sort big.txt      (id, timeout, priority, command)
 *     STATE T11-7 DONE 0                  (id, new state)
 */
#include "jobtable.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

pthread_mutex_t table_lock    = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t  table_changed = PTHREAD_COND_INITIALIZER;

static Job **jobs;
static int   cap;
static int   top;               /* highest n seen */

static int skip(const char *line, const char *why)
{
    fprintf(stderr, "apply: skipped (%s): %.100s\n", why, line);
    return -1;
}

int id_parse(const char *id, int *n)
{
    char prefix[16];
    size_t plen;
    const char *d;
    long v = 0;

    plen = (size_t)snprintf(prefix, sizeof prefix, "T%d-", TEAM);
    if (strncmp(id, prefix, plen) != 0)
        return -1;
    d = id + plen;
    if (*d < '1' || *d > '9')           /* no "", no "0", no leading zeros */
        return -1;
    for (; *d; d++) {
        if (*d < '0' || *d > '9')
            return -1;
        v = v * 10 + (*d - '0');
        if (v > MAX_JOBS)
            return -1;
    }
    *n = (int)v;
    return 0;
}

const char *job_id(const Job *j, char *buf, size_t size)
{
    snprintf(buf, size, "T%d-%d", TEAM, j->n);
    return buf;
}

Job *job_at(int n)
{
    return (n >= 1 && n <= top) ? jobs[n] : NULL;
}

Job *job_find(const char *id)
{
    int n;

    return id_parse(id, &n) == 0 ? job_at(n) : NULL;
}

int job_count(void)  { return top; }
int job_next_n(void) { return top + 1; }

int legal_transition(jstate from, jstate to)
{
    switch (from) {
    case ST_QUEUED:
        return to == ST_RUNNING || to == ST_CANCELLED;
    case ST_RUNNING:
        return to == ST_DONE || to == ST_KILLED || to == ST_CANCELLED ||
               to == ST_QUEUED;
    default:
        return 0;                       /* final states never change */
    }
}

static int next_field(const char **p, char *tok, size_t size)
{
    const char *s = *p;
    const char *sp = strchr(s, ' ');
    size_t n = sp ? (size_t)(sp - s) : strlen(s);

    if (n == 0 || n >= size)
        return -1;
    memcpy(tok, s, n);
    tok[n] = '\0';
    *p = sp ? sp + 1 : s + n;
    return 0;
}

static int make_room(int n)
{
    Job **bigger;
    int newcap = cap ? cap : 64;

    while (newcap <= n)
        newcap *= 2;
    if (newcap == cap)
        return 0;
    bigger = realloc(jobs, (size_t)newcap * sizeof *jobs);
    if (bigger == NULL)
        return -1;
    memset(bigger + cap, 0, (size_t)(newcap - cap) * sizeof *jobs);
    jobs = bigger;
    cap = newcap;
    return 0;
}

/* SUBMIT <id> <timeout> <priority> <cmd...> */
#define REPLAY_ID_MAX 1000000   /* replay rejects ids above this (fix) */
static int apply_submit(const char *line, const char *p)
{
    char id[32], t[16], pr[16];
    int n, timeout, priority;
    Job *j;

    if (next_field(&p, id, sizeof id) || next_field(&p, t, sizeof t) ||
        next_field(&p, pr, sizeof pr) || *p == '\0')
        return skip(line, "bad SUBMIT fields");
    if (id_parse(id, &n) != 0)
        return skip(line, "not one of our ids");
    if (n > REPLAY_ID_MAX)           /* corrupt line must not pre-allocate a
                                      * huge index array; real ids are low */
        return skip(line, "id implausibly large for replay");
    if (job_at(n) != NULL)
        return skip(line, "id already submitted");
    if (parse_int(t, 1, 86400 * 365, &timeout) != 0 ||
        parse_int(pr, 0, 9, &priority) != 0)
        return skip(line, "bad timeout or priority");
    if (make_room(n) != 0 || (j = calloc(1, sizeof *j)) == NULL)
        return skip(line, "out of memory");
    if ((j->cmd = strdup(p)) == NULL) {
        free(j);
        return skip(line, "out of memory");
    }
    j->n = n;
    j->timeout = timeout;
    j->priority = priority;
    j->state = ST_QUEUED;
    j->code = 0;
    j->worker = -1;
    j->queued_at = time(NULL);
    jobs[n] = j;
    if (n > top)
        top = n;                        /* new ids continue after this one */
    return 0;
}

/* STATE <id> <state words> */
static int apply_state(const char *line, const char *p)
{
    char id[32];
    jstate st;
    int code;
    Job *j;

    if (next_field(&p, id, sizeof id) != 0)
        return skip(line, "bad STATE fields");
    if ((j = job_find(id)) == NULL)
        return skip(line, "unknown id");
    if (state_parse(p, &st, &code) != 0)
        return skip(line, "unknown state");
    if (!legal_transition(j->state, st))
        return skip(line, "illegal state change");
    j->state = st;
    j->code = code;
    if (st == ST_QUEUED)
        j->queued_at = time(NULL);
    return 0;
}

int apply(const char *line)
{
    if (strncmp(line, "SUBMIT ", 7) == 0)
        return apply_submit(line, line + 7);
    if (strncmp(line, "STATE ", 6) == 0)
        return apply_state(line, line + 6);
    return skip(line, "unknown record");
}
