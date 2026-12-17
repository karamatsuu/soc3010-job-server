/* make unit-test: apply(), the state machine, ids and the policy, in memory. */
#include "jobtable.h"
#include "policy.h"

#include <stdio.h>
#include <string.h>

static int failed;

#define CHECK(cond) do { \
        if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failed++; } \
    } while (0)

static void round_trip(const char *text)
{
    char buf[64];
    jstate st;
    int code;

    CHECK(state_parse(text, &st, &code) == 0 &&
          strcmp(state_text(st, code, buf, sizeof buf), text) == 0);
}

int main(void)
{
    time_t now = 1000;  /* use a fixed clock for the aging boundary */
    char id[32];
    int n, eff;
    Job *j;

    CHECK(id_parse("T11-7", &n) == 0 && n == 7);
    CHECK(id_parse("T11-0", &n) != 0);
    CHECK(id_parse("T11-07", &n) != 0);
    CHECK(id_parse("T12-7", &n) != 0);
    CHECK(id_parse("T11-7x", &n) != 0);
    CHECK(id_parse("T11-99999999999", &n) != 0);
    snprintf(id, sizeof id, "T11-%d", MAX_JOBS);
    CHECK(id_parse(id, &n) == 0 && n == MAX_JOBS);
    snprintf(id, sizeof id, "T11-%d", MAX_JOBS + 1);
    CHECK(id_parse(id, &n) != 0);

    round_trip("QUEUED");
    round_trip("RUNNING");
    round_trip("DONE 0");
    round_trip("DONE 3");
    round_trip("DONE 255");
    round_trip("KILLED TIMEOUT");
    round_trip("KILLED SIGNAL 9");
    round_trip("CANCELLED");
    {
        jstate st;
        int code;
        CHECK(state_parse("DONE", &st, &code) != 0);
        CHECK(state_parse("DONE 256", &st, &code) != 0);
        CHECK(state_parse("KILLED SIGNAL 0", &st, &code) != 0);
        CHECK(state_parse("done 0", &st, &code) != 0);
    }

    CHECK(apply("SUBMIT T11-1 10 0 echo  two  spaces") == 0);
    CHECK((j = job_find("T11-1")) != NULL);
    CHECK(j && strcmp(j->cmd, "echo  two  spaces") == 0);
    CHECK(j && j->state == ST_QUEUED);
    CHECK(apply("SUBMIT T11-1 10 0 again") != 0);           /* duplicate */
    CHECK(apply("STATE T11-1 DONE 0") != 0);                /* QUEUED -> DONE */
    CHECK(apply("STATE T11-1 RUNNING") == 0);
    CHECK(apply("STATE T11-1 QUEUED") == 0);                /* worker lost */
    CHECK(apply("STATE T11-1 RUNNING") == 0);
    CHECK(apply("STATE T11-1 KILLED TIMEOUT") == 0);
    CHECK(j && j->state == ST_KILLED && j->code == KILLED_TIMEOUT);
    CHECK(apply("STATE T11-1 CANCELLED") != 0);             /* final */
    CHECK(apply("STATE T11-9 RUNNING") != 0);               /* unknown id */
    CHECK(apply("SUBMIT T11-5 0 0 x") != 0);                /* timeout 0 */
    CHECK(apply("SUBMIT T11-5 31536001 0 x") != 0);
    CHECK(apply("SUBMIT T11-5 10 10 x") != 0);
    CHECK(apply("garbage") != 0);
    CHECK(job_next_n() == 2);
    CHECK(apply("SUBMIT T11-5 31536000 0 x") == 0);
    CHECK(job_next_n() == 6);                               /* ids continue */

    CHECK(apply("SUBMIT T11-6 10 3 p3") == 0);
    CHECK(apply("SUBMIT T11-7 10 9 p9") == 0);
    if (!job_at(5) || !job_at(6) || !job_at(7))
        return 1;
    for (n = 5; n <= 7; n++)
        job_at(n)->queued_at = now;
    job_at(5)->queued_at = now - 9 * AGING_SECONDS + 1;
    j = policy_next(now, &eff);
    CHECK(j != NULL && j->n == 7 && eff == 9);              /* 8 loses to 9 */
    j = policy_next(now + 1, &eff);
    CHECK(j != NULL && j->n == 5 && eff == 9);              /* tie: oldest */
    j = policy_next(now + 1 + AGING_SECONDS, &eff);
    CHECK(j != NULL && j->n == 5 && eff == 9);              /* capped at 9 */

    CHECK(apply("STATE T11-5 CANCELLED") == 0);
    CHECK(apply("STATE T11-7 RUNNING") == 0);
    CHECK(policy_next(now, &eff) == job_at(6) && eff == 3);
    CHECK(apply("STATE T11-7 KILLED SIGNAL 9") == 0);
    CHECK(job_at(7)->state == ST_KILLED && job_at(7)->code == 9);
    CHECK(apply("STATE T11-6 RUNNING") == 0);
    CHECK(apply("STATE T11-6 CANCELLED") == 0);
    CHECK(policy_next(now, &eff) == NULL);

    printf(failed ? "unit-test: %d FAILED\n" : "unit-test: all passed\n", failed);
    return failed != 0;
}
