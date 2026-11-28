/* scheduler.h - choose the next job and run it.
 * Owner: Track C (scheduler.c + executor.c).
 */
#ifndef SCHEDULER_H
#define SCHEDULER_H

/* Start the scheduler run loop / worker thread(s). max_concurrent slots. */
int  scheduler_start(int max_concurrent);
void scheduler_stop(void);

/* Notify the scheduler that a new QUEUED job is available. */
void scheduler_notify(const char *id);

/* Executor entry point used by the scheduler: fork/exec the job's command,
 * set it RUNNING, journal START. Returns child pid, or -1. */
int  executor_launch(const char *id);

/* Reap a finished child (from the SIGCHLD path): record status, set
 * DONE/FAILED, journal EXIT. */
void executor_reap(int pid, int wstatus);

#endif
