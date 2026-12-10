/* policy.c - priority with aging: effective = priority + waited / AGING_SECONDS,
 * capped at 9; ties go to the oldest job. All priorities 0 gives FIFO. */
#include "policy.h"

Job *policy_next(time_t now, int *effective)
{
    /* O(all jobs): scans finished jobs too. Fine at assignment scale; a
     * ready-list of QUEUED ids would make dispatch O(queued). */
    Job *best = NULL;
    int best_eff = -1;
    int n;

    for (n = 1; n <= job_count(); n++) {
        Job *j = job_at(n);
        long waited;
        int eff;

        if (j == NULL || j->state != ST_QUEUED)
            continue;
        waited = (long)(now - j->queued_at);
        if (waited < 0)
            waited = 0;
        eff = j->priority + (int)(waited / AGING_SECONDS);
        if (eff > 9)
            eff = 9;
        if (eff > best_eff) {           /* strict: the older job keeps a tie */
            best = j;
            best_eff = eff;
        }
    }
    if (effective != NULL)
        *effective = best_eff;
    return best;
}
