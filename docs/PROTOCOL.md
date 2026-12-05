# Shared Contracts — Protocol, Job Model, and Journal Grammar

> **Everyone reads this file first.** These three contracts are the seams between
> the five work tracks. Nothing compiles together until they are agreed. If you
> need to change one, open a PR against this file and tag the owners of the
> tracks it touches — do **not** change it silently in your own module.

---

## 1. The `Job` struct (owned by Track B, consumed by everyone)

```c
typedef enum {
    JOB_QUEUED,     /* accepted, waiting to run            */
    JOB_RUNNING,    /* fork/exec done, child alive         */
    JOB_DONE,       /* child exited 0                      */
    JOB_FAILED,     /* child exited non-zero or killed     */
    JOB_CANCELLED   /* cancelled before or during run      */
} job_state;

typedef struct {
    char      id[32];     /* e.g. "T12-7" — unique, assigned at SUBMIT */
    int       priority;   /* higher runs first                        */
    int       nice;       /* passed to the child (scheduling hint)     */
    char      cmd[3072];  /* the command line to exec via /bin/sh -c   */
    job_state state;
    pid_t     pid;        /* valid only while RUNNING                  */
    int       exit_status;/* valid only once DONE/FAILED               */
    long      submit_ts;  /* unix seconds                              */
    long      start_ts;
    long      end_ts;
} Job;
```

Rule of thumb: a field is only meaningful in the states noted. Readers must check
`state` before trusting `pid`/`exit_status`.

---

## 2. Client ↔ Server wire protocol (owned by Track A)

Line-based ASCII over TCP. One request per line (`\n`-terminated), one or more
response lines, terminated by a line containing only `.`.

| Request                                   | Success response            |
|-------------------------------------------|-----------------------------|
| `SUBMIT <priority> <nice> <cmd...>`        | `OK <jobid>`                |
| `STATUS <jobid>`                           | `STATUS <jobid> <state> [exit]` |
| `LIST`                                     | one `JOB ...` line per job  |
| `CANCEL <jobid>`                           | `OK <jobid>`                |
| `SHUTDOWN`                                 | `OK`                        |

Errors: a single line `ERR <reason>`. The server assigns the `<jobid>`; clients
never choose it.

---

## 3. Journal grammar (owned by Track D, written by whoever mutates state)

`journal.h` stores **one text line per state-changing event** (no `\n` in the
payload, ≤ 4095 bytes, `fsync`'d before the client is told "OK"). On startup the
server opens the journal read-side and feeds every line to `apply()`, which
replays the event onto the in-memory job table. The on-disk order **is** the
source of truth.

```
SUBMIT <jobid> <priority> <nice> <cmd...>     # creates a QUEUED job
START  <jobid> <pid> <start_ts>               # QUEUED  -> RUNNING
EXIT   <jobid> <exit_status> <end_ts>         # RUNNING -> DONE/FAILED
CANCEL <jobid> <ts>                           # -> CANCELLED
```

The first token is the verb; `apply()` switches on it. The `SUBMIT` line is
deliberately the same shape as the example in `journal.h`:

```
SUBMIT T12-7 10 0 echo hello
```

### Ordering invariant (the whole point of the project)

For every job the journal must contain a `SUBMIT` **before** any `START`, and a
`START` before any `EXIT`. A process that dies mid-write leaves a torn final
line; `journal_next()` drops it, so replay is always consistent. Write the
journal record **before** acting (true write-ahead logging): log `START` and
`fsync` *before* the `exec`, log `EXIT` *before* you report completion.

### Replay rules and recovery policy (Track D, `src/recovery.c`)

- `apply()` replays records **in journal order** through the job table's own
  state machine. A record that is malformed or would be an illegal transition
  (e.g. `EXIT` before `START`, a second `SUBMIT` for an id) is skipped with a
  message on stderr; it changes nothing. Fields are separated by exactly one
  space; `SUBMIT`'s `<cmd...>` is the rest of the line, byte for byte.
- `EXIT` with `exit_status` 0 → `DONE`, anything else → `FAILED`.
- **Jobs left `RUNNING`** (the server died while they ran): when the restarted
  server opens the journal for writing (`recovery_open`, after replay), each
  one gets an `EXIT <jobid> -1 <now>` record, journaled and applied like any
  other, so it ends `FAILED` with exit status **-1 = "lost in a crash"**
  (`RECOVERY_EXIT_LOST`). Writers must never journal -1 for a real exit. Such
  jobs are not re-queued (the command may already have had side effects, and
  there is no `RUNNING → QUEUED` step) and the old child is not killed (it is
  no longer our child and its pid may have been reused). `QUEUED` jobs simply
  wait to be scheduled again.
- `SUBMIT` carries no timestamp, so a replayed job has `submit_ts = 0`.
