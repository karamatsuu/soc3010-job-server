/* jobtable.c - Track B. In-memory job table + state machine.
 * TODO(Track B): implement a thread-safe table (mutex + hash map or array),
 * id generation, and legal-transition enforcement. See include/jobtable.h.
 */
#include "jobtable.h"
#include <string.h>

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

int  jobtable_init(void)            { return 0; /* TODO */ }
void jobtable_destroy(void)         { /* TODO */ }
Job *jobtable_find(const char *id)  { (void)id; return 0; /* TODO */ }
int  jobtable_set_state(const char *id, job_state next)
                                    { (void)id; (void)next; return 0; /* TODO */ }
void jobtable_foreach(int (*cb)(const Job *, void *), void *ctx)
                                    { (void)cb; (void)ctx; /* TODO */ }
void jobtable_new_id(char *out)     { strcpy(out, "T0-0"); /* TODO */ }

Job *jobtable_insert(const char *id, int priority, int nice,
                     const char *cmd, long submit_ts)
{
    (void)id; (void)priority; (void)nice; (void)cmd; (void)submit_ts;
    return 0; /* TODO */
}
