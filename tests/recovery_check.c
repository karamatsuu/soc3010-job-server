/* recovery_check.c - Track D tests for src/recovery.c.
 *
 *   recovery-check selftest
 *       Unit tests: record format, apply() of every verb, rejected records,
 *       torn tail, missing journal, jobs left RUNNING at restart.
 *
 *   recovery-check run <journal> <ops> <seed>
 *       Start up like the server does (replay, then open), then do <ops>
 *       random state changes the way the server does them: journal first,
 *       then change the table. <ops> = -1 runs until killed (kill -9 it).
 *       On a normal end, print the live job table (see dump below).
 *
 *   recovery-check dump <journal>
 *       Replay the journal into an empty table and print it, one job per
 *       line, sorted by id: id|state|priority|nice|pid|exit|start|end|cmd
 *       (submit_ts is left out: the SUBMIT record does not carry it).
 *
 * tests/recovery_crash_test.sh drives run/dump and checks the tables against
 * tests/journal_model.awk, an independent reading of the journal grammar.
 */
#define _POSIX_C_SOURCE 200809L

#include "jobtable.h"
#include "journal.h"
#include "recovery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------- dump */

typedef struct { Job *v; size_t n, cap; } joblist;

static int copy_cb(const Job *j, void *ctx)
{
    joblist *l = ctx;
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->v = realloc(l->v, l->cap * sizeof *l->v);
        if (!l->v) { perror("realloc"); exit(2); }
    }
    l->v[l->n++] = *j;
    return 0;
}

static int by_id(const void *a, const void *b)
{
    return strcmp(((const Job *)a)->id, ((const Job *)b)->id);
}

static void dump_table(FILE *out)
{
    joblist l = { NULL, 0, 0 };
    jobtable_foreach(copy_cb, &l);
    if (l.n)
        qsort(l.v, l.n, sizeof *l.v, by_id);
    for (size_t i = 0; i < l.n; i++) {
        const Job *j = &l.v[i];
        fprintf(out, "%s|%s|%d|%d|%d|%d|%ld|%ld|%s\n", j->id,
                job_state_name(j->state), j->priority, j->nice, (int)j->pid,
                j->exit_status, j->start_ts, j->end_ts, j->cmd);
    }
    free(l.v);
}

/* ---------------------------------------------------------------- workload */

static char (*ids)[32];
static size_t nids, capids;

static void remember(const char *id)
{
    if (nids == capids) {
        capids = capids ? capids * 2 : 256;
        ids = realloc(ids, capids * sizeof *ids);
        if (!ids) { perror("realloc"); exit(2); }
    }
    snprintf(ids[nids++], 32, "%s", id);
}

static int remember_cb(const Job *j, void *ctx)
{
    (void)ctx;
    remember(j->id);
    return 0;
}

/* A random known job whose state is in mask (bit per job_state), or NULL. */
static Job *pick(unsigned mask)
{
    size_t start, i;

    if (nids == 0)
        return NULL;
    start = (size_t)rand() % nids;
    for (i = 0; i < nids; i++) {
        Job *j = jobtable_find(ids[(start + i) % nids]);
        if (j && (mask & (1u << j->state)))
            return j;
    }
    return NULL;
}

static void fail(const char *what, const char *id)
{
    fprintf(stderr, "run: %s failed for %s\n", what, id);
    exit(1);
}

static void one_op(void)
{
    static const int statuses[] = { 0, 0, 0, 1, 2, 127, 137, 143 };
    char id[32], cmd[256];
    long now = (long)time(NULL);
    Job *j;
    int r = rand() % 10;

    if (r < 4 || nids == 0) {                       /* SUBMIT */
        int prio = rand() % 21 - 10, nice = rand() % 20;
        jobtable_new_id(id);
        /* odd spacing on purpose: cmd must come back byte for byte */
        snprintf(cmd, sizeof cmd, "echo  job %s\tsays  'hi  there' | tr a-z A-Z",
                 id);
        if (journal_submit(id, prio, nice, cmd) < 0) fail("journal_submit", id);
        if (!jobtable_insert(id, prio, nice, cmd, now)) fail("insert", id);
        remember(id);
    } else if (r < 7 && (j = pick(1u << JOB_QUEUED))) {   /* START */
        int pid = 1000 + rand() % 60000;
        if (journal_start(j->id, pid, now) < 0) fail("journal_start", j->id);
        if (jobtable_set_state(j->id, JOB_RUNNING) < 0) fail("start", j->id);
        j->pid = pid;
        j->start_ts = now;
    } else if (r < 9 && (j = pick(1u << JOB_RUNNING))) {  /* EXIT */
        int st = statuses[rand() % (int)(sizeof statuses / sizeof *statuses)];
        if (journal_exit(j->id, st, now) < 0) fail("journal_exit", j->id);
        if (jobtable_set_state(j->id, st ? JOB_FAILED : JOB_DONE) < 0)
            fail("exit", j->id);
        j->exit_status = st;
        j->end_ts = now;
    } else if ((j = pick((1u << JOB_QUEUED) | (1u << JOB_RUNNING)))) { /* CANCEL */
        if (journal_cancel(j->id, now) < 0) fail("journal_cancel", j->id);
        if (jobtable_set_state(j->id, JOB_CANCELLED) < 0) fail("cancel", j->id);
        j->end_ts = now;
    }
}

static int cmd_run(const char *path, long ops, unsigned seed)
{
    srand(seed);
    jobtable_init();
    recovery_replay(path);
    if (recovery_open(path) < 0) {
        perror("recovery_open");
        return 1;
    }
    jobtable_foreach(remember_cb, NULL);
    for (long i = 0; ops < 0 || i < ops; i++)
        one_op();
    dump_table(stdout);
    recovery_close();
    return 0;
}

static int cmd_dump(const char *path)
{
    jobtable_init();
    recovery_replay(path);
    dump_table(stdout);
    return 0;
}

/* ---------------------------------------------------------------- selftest */

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
                   failures++; } } while (0)

static char tmpdir[] = "/tmp/recovery-check-XXXXXX";
static char jpath[64];

static void fresh(void)
{
    recovery_close();
    jobtable_destroy();
    jobtable_init();
    unlink(jpath);
}

static void write_file(const char *text)
{
    FILE *f = fopen(jpath, "w");
    fputs(text, f);
    fclose(f);
}

static char *read_file(void)
{
    static char buf[1 << 16];
    FILE *f = fopen(jpath, "r");
    size_t n = 0;
    if (f) { n = fread(buf, 1, sizeof buf - 1, f); fclose(f); }
    buf[n] = '\0';
    return buf;
}

static void test_record_format(void)
{
    fresh();
    CHECK(journal_submit("T1-0", 10, 0, "echo hello") == -1);  /* not open */
    CHECK(recovery_open(jpath) == 0);
    CHECK(journal_submit("T1-0", 10, 0, "echo hello") == 0);
    CHECK(journal_submit("T2-0", -5, 19, "  a  b\tc ") == 0);
    CHECK(journal_start("T1-0", 4242, 1700000001) == 0);
    CHECK(journal_exit("T1-0", 3, 1700000002) == 0);
    CHECK(journal_cancel("T2-0", 1700000003) == 0);
    CHECK(strcmp(read_file(),
                 "SUBMIT T1-0 10 0 echo hello\n"
                 "SUBMIT T2-0 -5 19   a  b\tc \n"
                 "START T1-0 4242 1700000001\n"
                 "EXIT T1-0 3 1700000002\n"
                 "CANCEL T2-0 1700000003\n") == 0);

    /* refused, and nothing written */
    char big[3100];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    CHECK(journal_submit("T3-0", 0, 0, "two\nlines") == -1);
    CHECK(journal_submit("T3-0", 0, 0, "") == -1);
    CHECK(journal_submit("T3-0", 0, 0, big) == -1);           /* > Job.cmd */
    CHECK(journal_submit("bad id", 0, 0, "x") == -1);
    CHECK(journal_submit("", 0, 0, "x") == -1);
    CHECK(journal_submit("T0123456789012345678901234567890", 0, 0, "x") == -1);
    CHECK(journal_start("T1-0", 0, 1) == -1);
    CHECK(strstr(read_file(), "T3-0") == NULL);
    printf("  ok: record format\n");
}

static void test_replay(void)
{
    Job *a, *b, *c, *d;

    fresh();
    write_file("SUBMIT T1-0 10 0 echo hello\n"
               "SUBMIT T2-0 -5 19   a  b\tc \n"
               "SUBMIT T3-0 0 0 false\n"
               "SUBMIT T4-0 1 2 sleep 100\n"
               "START T1-0 4242 1700000001\n"
               "START T3-0 4243 1700000002\n"
               "START T4-0 4244 1700000003\n"
               "EXIT T1-0 0 1700000005\n"
               "EXIT T3-0 1 1700000006\n"
               "CANCEL T2-0 1700000007\n"
               "CANCEL T4-0 1700000008\n");
    CHECK(recovery_replay(jpath) == 11);
    a = jobtable_find("T1-0"); b = jobtable_find("T2-0");
    c = jobtable_find("T3-0"); d = jobtable_find("T4-0");
    CHECK(a && a->state == JOB_DONE && a->exit_status == 0 && a->pid == 4242 &&
          a->priority == 10 && a->nice == 0 && strcmp(a->cmd, "echo hello") == 0 &&
          a->start_ts == 1700000001 && a->end_ts == 1700000005);
    CHECK(b && b->state == JOB_CANCELLED && b->priority == -5 && b->nice == 19 &&
          strcmp(b->cmd, "  a  b\tc ") == 0 && b->end_ts == 1700000007);
    CHECK(c && c->state == JOB_FAILED && c->exit_status == 1);
    CHECK(d && d->state == JOB_CANCELLED && d->pid == 4244);

    /* ids minted after replay never collide with replayed ones */
    char id[32];
    jobtable_new_id(id);
    CHECK(jobtable_find(id) == NULL);
    printf("  ok: replay of every verb\n");
}

static void test_rejected(void)
{
    Job *j;

    fresh();
    apply("SUBMIT T1-0 10 0 echo hi");
    apply("SUBMIT T1-0 99 9 rm -rf /");       /* duplicate id: ignored      */
    apply("SUBMIT T2-0 10 0");                /* no cmd                      */
    apply("SUBMIT T2-0 10 0 ");               /* empty cmd                   */
    apply("SUBMIT T2-0 ten 0 x");             /* bad number                  */
    apply("SUBMIT T2-0 99999999999 0 x");     /* out of int range            */
    apply("EXIT T1-0 0 5");                   /* EXIT before START           */
    apply("START T9-0 1 5");                  /* unknown job                 */
    apply("START T1-0 0 5");                  /* pid 0                       */
    apply("START T1-0 12 5 extra");           /* trailing junk               */
    apply("START T1-0  12 5");                /* double space                */
    apply("START T1-0 12");                   /* missing field               */
    apply("FROB T1-0 1 2");                   /* unknown verb                */
    apply("");
    apply(NULL);
    j = jobtable_find("T1-0");
    CHECK(j && j->state == JOB_QUEUED && j->priority == 10 &&
          strcmp(j->cmd, "echo hi") == 0 && j->pid == 0);
    CHECK(jobtable_find("T2-0") == NULL);

    apply("START T1-0 77 5");
    apply("START T1-0 78 6");                 /* already RUNNING             */
    apply("CANCEL T1-0 7");
    apply("EXIT T1-0 0 8");                   /* after CANCEL: terminal      */
    apply("CANCEL T1-0 9");                   /* twice                       */
    CHECK(j->state == JOB_CANCELLED && j->pid == 77 && j->start_ts == 5 &&
          j->end_ts == 7 && j->exit_status == 0);

    /* negative status (the "lost" status) parses and means FAILED */
    apply("SUBMIT T3-0 0 0 x");
    apply("START T3-0 5 1");
    apply("EXIT T3-0 -1 2");
    j = jobtable_find("T3-0");
    CHECK(j && j->state == JOB_FAILED && j->exit_status == RECOVERY_EXIT_LOST);
    printf("  ok: bad and illegal records are skipped\n");
}

static void test_torn_tail_and_missing(void)
{
    fresh();
    CHECK(recovery_replay(jpath) == 0);        /* no journal yet */
    write_file("SUBMIT T1-0 10 0 echo hello\nSTART T1-0 42");   /* torn START */
    CHECK(recovery_replay(jpath) == 1);
    CHECK(jobtable_find("T1-0")->state == JOB_QUEUED);
    CHECK(recovery_open(jpath) == 0);          /* cuts the torn line off */
    CHECK(strcmp(read_file(), "SUBMIT T1-0 10 0 echo hello\n") == 0);
    CHECK(journal_start("T1-0", 43, 1) == 0);
    CHECK(strcmp(read_file(),
                 "SUBMIT T1-0 10 0 echo hello\nSTART T1-0 43 1\n") == 0);
    printf("  ok: torn last line, missing journal\n");
}

static void test_orphans(void)
{
    Job *a, *b;
    const char *text;

    fresh();
    write_file("SUBMIT T1-0 1 0 sleep 60\n"
               "SUBMIT T2-0 1 0 sleep 60\n"
               "SUBMIT T3-0 1 0 sleep 60\n"
               "START T1-0 100 10\n"
               "START T2-0 101 11\n"
               "EXIT T2-0 0 12\n");
    recovery_replay(jpath);
    CHECK(jobtable_find("T1-0")->state == JOB_RUNNING);
    CHECK(recovery_open(jpath) == 0);
    a = jobtable_find("T1-0");
    b = jobtable_find("T3-0");
    CHECK(a->state == JOB_FAILED && a->exit_status == RECOVERY_EXIT_LOST);
    CHECK(b->state == JOB_QUEUED);             /* queued jobs just wait again */
    text = read_file();
    CHECK(strstr(text, "EXIT T1-0 -1 ") != NULL);
    CHECK(strstr(text, "EXIT T2-0 0 12\n") != NULL);
    CHECK(strstr(text, "EXIT T2-0 -1") == NULL);

    /* the next start replays to the same table, with no new records */
    long lost_end = a->end_ts;
    recovery_close();
    jobtable_destroy();
    jobtable_init();
    size_t before = strlen(read_file());
    recovery_replay(jpath);
    CHECK(recovery_open(jpath) == 0);
    CHECK(strlen(read_file()) == before);
    CHECK(jobtable_find("T1-0")->state == JOB_FAILED &&
          jobtable_find("T1-0")->end_ts == lost_end);
    printf("  ok: jobs left RUNNING become FAILED (exit -1), journaled\n");
}

static int cmd_selftest(void)
{
    if (!mkdtemp(tmpdir)) { perror("mkdtemp"); return 2; }
    snprintf(jpath, sizeof jpath, "%s/jobs.log", tmpdir);
    jobtable_init();
    printf("recovery tests:\n");
    test_record_format();
    test_replay();
    test_rejected();
    test_torn_tail_and_missing();
    test_orphans();
    recovery_close();
    unlink(jpath);
    rmdir(tmpdir);
    if (failures) {
        printf("%d FAILED\n", failures);
        return 1;
    }
    printf("ALL PASSED\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "selftest") == 0)
        return cmd_selftest();
    if (argc == 5 && strcmp(argv[1], "run") == 0)
        return cmd_run(argv[2], atol(argv[3]), (unsigned)atol(argv[4]));
    if (argc == 3 && strcmp(argv[1], "dump") == 0)
        return cmd_dump(argv[2]);
    fprintf(stderr, "usage: %s selftest | run <journal> <ops> <seed> | "
                    "dump <journal>\n", argv[0]);
    return 2;
}
