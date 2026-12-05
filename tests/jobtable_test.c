/* jobtable_test.c - Track B unit tests. Build: see `make jobtable-test`.
 * Exercises insert/find, the legal/illegal state machine, unique id
 * generation (incl. recovery-safe bumping), and concurrent inserts.
 */
#include "jobtable.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static int count_cb(const Job *j, void *ctx) { (void)j; (*(int *)ctx)++; return 0; }

static void test_insert_find(void)
{
    Job *j = jobtable_insert("T1-0", 10, 0, "echo hello", 100);
    assert(j && strcmp(j->id, "T1-0") == 0);
    assert(j->state == JOB_QUEUED && j->priority == 10);
    assert(jobtable_find("T1-0") == j);          /* stable pointer */
    assert(jobtable_find("nope") == NULL);

    /* duplicate id is idempotent, returns the same record */
    assert(jobtable_insert("T1-0", 99, 9, "other", 200) == j);
    assert(j->priority == 10);                    /* unchanged */
    printf("  ok: insert/find\n");
}

static void test_state_machine(void)
{
    jobtable_insert("S1", 0, 0, "x", 0);
    assert(jobtable_set_state("S1", JOB_RUNNING) == 0);   /* QUEUED->RUNNING  */
    assert(jobtable_set_state("S1", JOB_QUEUED)  == -1);  /* illegal back     */
    assert(jobtable_set_state("S1", JOB_DONE)    == 0);   /* RUNNING->DONE    */
    assert(jobtable_set_state("S1", JOB_FAILED)  == -1);  /* terminal, illegal*/
    assert(jobtable_set_state("ghost", JOB_DONE) == -1);  /* missing id       */

    jobtable_insert("S2", 0, 0, "y", 0);
    assert(jobtable_set_state("S2", JOB_CANCELLED) == 0); /* QUEUED->CANCELLED*/
    printf("  ok: state machine\n");
}

static void test_id_generation(void)
{
    char a[32], b[32];
    jobtable_new_id(a);
    jobtable_new_id(b);
    assert(strcmp(a, b) != 0);                    /* unique */

    /* an explicit high id (as if replayed from the journal) must push the
     * generator past it so later ids never collide */
    jobtable_insert("T500-0", 0, 0, "z", 0);
    char c[32];
    jobtable_new_id(c);
    assert(jobtable_find(c) == NULL);             /* fresh id, no collision */
    printf("  ok: id generation (recovery-safe)\n");
}

static void *inserter(void *arg)
{
    long base = (long)arg;
    char id[32];
    for (int i = 0; i < 200; i++) {
        snprintf(id, sizeof id, "C%ld-%d", base, i);
        jobtable_insert(id, 0, 0, "c", 0);
    }
    return NULL;
}

static void test_concurrency(void)
{
    pthread_t t[4];
    for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, inserter, (void *)i);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);

    int n = 0;
    jobtable_foreach(count_cb, &n);
    assert(n >= 4 * 200);                          /* all inserts survived */
    printf("  ok: concurrency (%d jobs)\n", n);
}

int main(void)
{
    jobtable_init();
    printf("jobtable tests:\n");
    test_insert_find();
    test_state_machine();
    test_id_generation();
    test_concurrency();
    jobtable_destroy();
    printf("ALL PASSED\n");
    return 0;
}
