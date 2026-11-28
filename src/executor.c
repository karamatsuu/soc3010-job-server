/* executor.c - Track C. fork/exec a job and reap the child.
 * TODO(Track C): journal_start() BEFORE exec (write-ahead); fork + exec
 * "/bin/sh -c cmd" with nice(); SIGCHLD/waitpid -> journal_exit() +
 * jobtable_set_state(DONE/FAILED). No zombies.
 */
#include "scheduler.h"

int  executor_launch(const char *id)        { (void)id; return -1; /* TODO */ }
void executor_reap(int pid, int wstatus)    { (void)pid; (void)wstatus; /* TODO */ }
