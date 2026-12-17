/* jobtable.h - the one job table. Changed only by apply(); callers hold table_lock. */
#ifndef JOBTABLE_H
#define JOBTABLE_H

#include <pthread.h>
#include <stddef.h>
#include <time.h>

#include "proto.h"

#define MAX_JOBS 1000000    /* same bound on new submissions and replay */
#define APPLY_NOMEM (-2)

typedef struct {
    int     n;          /* id T<TEAM>-<n>; also the submit order */
    int     timeout;
    int     priority;
    char   *cmd;
    jstate  state;
    int     code;
    int     worker;     /* not journaled: slot holding the job, or -1 */
    int     cancel_pending; /* a running job is awaiting a cancellation report */
    time_t  queued_at;  /* not journaled: for aging */
} Job;

extern pthread_mutex_t table_lock;
extern pthread_cond_t  table_changed;

int   apply(const char *line);        /* 0 applied, -1 malformed, APPLY_NOMEM fatal */
int   legal_transition(jstate from, jstate to);
Job  *job_find(const char *id);
Job  *job_at(int n);
int   job_count(void);
int   job_next_n(void);
const char *job_id(const Job *j, char *buf, size_t size);
int   id_parse(const char *id, int *n);

#endif
