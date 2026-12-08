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

    CHECK(state_parse(text, &st, &code) == 0);
    CHECK(strcmp(state_text(st, code, buf, sizeof buf), text) == 0);
}

int main(void)
{
    time_t now = time(NULL);
    int n, eff;
    Job *j;

    if (freopen("/dev/null", "w", stderr) == NULL)  /* apply() explains skips */
        return 1;

    CHECK(id_parse("T11-7", &n) == 0 && n == 7);
    CHECK(id_parse("T11-0", &n) != 0);
    CHECK(id_parse("T11-07", &n) != 0);
    CHECK(id_parse("T12-7", &n) != 0);
    CHECK(id_parse("T11-7x", &n) != 0);
    CHECK(id_parse("T11-99999999999", &n) != 0);

    round_trip("QUEUED");
    round_trip("RUNNING");
    round_trip("DONE 3");
    round_trip("KILLED TIMEOUT");
    round_trip("KILLED SIGNAL 9");
    round_trip("CANCELLED");
    {
        jstate st;
        int code;
        CHECK(state_parse("DONE", &st, &code) != 0);
        CHECK(state_parse("KILLED SIGNAL 0", &st, &code) != 0);
        CHECK(state_parse("done 0", &st, &code) != 0);
    }

    CHECK(apply("SUBMIT T11-1 10 0 echo  two  spaces") == 0);
    CHECK((j = job_find("T11-1")) != NULL);
    CHECK(strcmp(j->cmd, "echo  two  spaces") == 0);
    CHECK(j->state == ST_QUEUED);
    CHECK(apply("SUBMIT T11-1 10 0 again") != 0);           /* duplicate */
    CHECK(apply("STATE T11-1 DONE 0") != 0);                /* QUEUED -> DONE */
    CHECK(apply("STATE T11-1 RUNNING") == 0);
    CHECK(apply("STATE T11-1 QUEUED") == 0);                /* worker lost */
    CHECK(apply("STATE T11-1 RUNNING") == 0);
    CHECK(apply("STATE T11-1 KILLED TIMEOUT") == 0);
    CHECK(j->state == ST_KILLED && j->code == KILLED_TIMEOUT);
    CHECK(apply("STATE T11-1 CANCELLED") != 0);             /* final */
    CHECK(apply("STATE T11-9 RUNNING") != 0);               /* unknown id */
    CHECK(apply("SUBMIT T11-5 0 0 x") != 0);                /* timeout 0 */
    CHECK(apply("garbage") != 0);
    CHECK(job_next_n() == 2);
    CHECK(apply("SUBMIT T11-5 10 0 x") == 0);
    CHECK(job_next_n() == 6);                               /* ids continue */

    CHECK(apply("SUBMIT T11-6 10 3 p3") == 0);
    CHECK(apply("SUBMIT T11-7 10 9 p9") == 0);
    j = policy_next(now, &eff);
    CHECK(j != NULL && j->n == 7 && eff == 9);              /* highest first */
    job_at(5)->queued_at = now - 100;                       /* aged to 9 */
    j = policy_next(now, &eff);
    CHECK(j != NULL && j->n == 5 && eff == 9);              /* tie: oldest */

    printf(failed ? "unit-test: %d FAILED\n" : "unit-test: all passed\n", failed);
    return failed != 0;
}
