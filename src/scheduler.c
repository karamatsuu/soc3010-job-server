/* scheduler.c - Track C. Pick the next QUEUED job by priority and run it.
 * TODO(Track C): run loop / worker thread; call executor_launch() when a
 * slot is free. See include/scheduler.h.
 */
#include "scheduler.h"

int  scheduler_start(int max_concurrent) { (void)max_concurrent; return 0; /* TODO */ }
void scheduler_stop(void)                { /* TODO */ }
void scheduler_notify(const char *id)    { (void)id; /* TODO */ }
