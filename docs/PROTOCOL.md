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

---

## 4. Server <-> worker protocol (owned by the Worker component)

The worker is a separate program (`./worker <server-host> <server-port> [K]`)
that runs on a **different machine** from the server. It connects to the
server itself, so the server needs no list of workers. One message per line,
each ending in `\n`; both sides read in a loop with a buffer, because one
`write` is not one `read`.

| Direction        | Message                                   | Meaning |
|------------------|-------------------------------------------|---------|
| worker -> server | `HELLO <K>`                               | First line on the connection: the worker runs at most K jobs at once. Tells a worker apart from a client. |
| server -> worker | `JOB <id> <timeout> <cmd>`                | Run this job. `<timeout>` is whole seconds, at least 1. `<cmd>` is the rest of the line, byte for byte, run as `/bin/sh -c "<cmd>"`. |
| server -> worker | `CANCEL <id>`                             | Kill this job if it is running on this worker. |
| worker -> server | `REPORT <id> <len> <state>` + `<len>` bytes | The job has finished. `<state>` is the rest of the line; exactly `<len>` bytes of captured output (stdout and stderr) follow the newline. |
| worker -> server | `BUSY <id>`                               | Safety net: a `JOB` arrived but all K slots are full. The server puts the job back to QUEUED. A correct server never triggers it. |

`<state>` in `REPORT` is one of (Details 1 §4.2, §5.3):

- `DONE <code>` — the job exited by itself; `<code>` is its exit code
  (`exit 3` -> `DONE 3`).
- `KILLED TIMEOUT` — the worker killed it because its timeout expired.
- `CANCELLED` — the worker killed it because of a `CANCEL`.
- `KILLED SIGNAL <n>` — it died from signal `<n>` for any other reason. When
  the worker itself gets SIGTERM it kills its jobs and reports
  `KILLED SIGNAL 9`.

Example: `REPORT T12-7 6 DONE 0\n` followed by the 6 bytes `hello\n`.

The length comes **before** the state on purpose: a state can be several words
(`KILLED TIMEOUT`, `DONE 3`), so the receiver takes it as the rest of the line
with no extra parsing.

There is no "started" message: the server marks a job RUNNING (and journals
it) before it sends `JOB`.

A `CANCEL` for a job the worker no longer has (it already finished) is
ignored by the worker; answering `ALREADY FINISHED` to the client is the
server's job.

### What the server does for the worker

- Counts free slots per worker and never sends more than K jobs to one worker.
- Sends `CANCEL <id>` to the worker that runs the job.
- On `REPORT`, writes the output to `out/<id>` **first**, then journals the
  final state (Details 2 §2.3).
- On `BUSY <id>`, and when a worker disconnects, puts that worker's jobs back
  to QUEUED.
