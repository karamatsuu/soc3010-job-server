/* jobtable.h - the in-memory job table and the Job model.
 * Owner: Track B. Consumed by A, C, D. See docs/PROTOCOL.md section 1.
 */
#ifndef JOBTABLE_H
#define JOBTABLE_H

#include <sys/types.h>

typedef enum {
    JOB_QUEUED,
    JOB_RUNNING,
    JOB_DONE,
    JOB_FAILED,
    JOB_CANCELLED
} job_state;

typedef struct {
    char      id[32];
    int       priority;
    int       nice;
    char      cmd[3072];
    job_state state;
    pid_t     pid;
    int       exit_status;
    long      submit_ts;
    long      start_ts;
    long      end_ts;
} Job;

/* Lifecycle */
int  jobtable_init(void);
void jobtable_destroy(void);

/* Returns a pointer to the stored job, or NULL. Thread-safe. */
Job *jobtable_insert(const char *id, int priority, int nice,
                     const char *cmd, long submit_ts);
Job *jobtable_find(const char *id);

/* Enforces the legal state machine; returns 0 on success, -1 if illegal. */
int  jobtable_set_state(const char *id, job_state next);

/* Iterate every job (e.g. for LIST). cb returns 0 to continue. */
void jobtable_foreach(int (*cb)(const Job *, void *), void *ctx);

/* Generate the next unique job id into out (size >= 32). */
void jobtable_new_id(char *out);

const char *job_state_name(job_state s);

#endif
