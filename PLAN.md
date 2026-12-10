# Team Plan — 5 Tracks

> **Status (Track E PR):** the course PDFs (Details 1 §5, Details 2) fix the
> programs as `server`, `worker` and `client`, with a worker process that
> connects to the server. The code now follows them; the tracks below are kept
> for history, with file lists updated. Ownership for grading uses the five
> components of Details 1 — see the table in `README.md`. Wire and journal
> formats: `docs/PROTOCOL.md`.

This splits the job-server term project into **five tracks that can be worked in
parallel** once the shared contracts in [`docs/PROTOCOL.md`](docs/PROTOCOL.md)
are agreed. Each track owns a set of files and a clear interface so people are
not editing the same code.

## How the pieces fit

```
          client  ──TCP──►  server (Track A)
                                │ dispatch
          ┌─────────────┬──────┴───────┬──────────────┐
          ▼             ▼              ▼              ▼
   Job table (B)   Scheduler (C)   Executor (C)   Journal (D)
          └──────── replay on startup ◄───────────────┘
                 Build • tests • client UX (E)
```

## Day-1 decision (whole team, before coding)

Lock down the three contracts in `docs/PROTOCOL.md`: the `Job` struct, the wire
protocol, and the journal grammar. Everything below depends on them. Put
anyone's proposed change to these behind a PR.

---

## Track A — Server core & networking
**Owner:** _Person 1_ · **Files:** `src/server.c`, `src/proto.[ch]`

- The `main()` server loop: create the listening socket, accept connections,
  read one request line at a time, dispatch on the verb, write the response.
- Owns the **wire protocol** (section 2 of PROTOCOL.md). Parses `SUBMIT`,
  `STATUS`, `LIST`, `CANCEL`, `SHUTDOWN`; validates arguments; formats replies.
- Graceful shutdown: stop accepting, let running jobs finish or be reaped.
- **Provides:** calls into the job table (B), scheduler (C), journal (D).
- **Depends on:** the `Job` struct and the handler signatures from B/C/D.
- **Done when:** a `telnet`/`nc` session can submit a job and get `OK <id>`.

## Track B — Job table & data model
**Owner:** _Person 2_ · **Files:** `src/jobtable.[ch]`

- Defines the `Job` struct and the in-memory table (hash map or array keyed by
  job id). Thread-safe (a mutex is fine for this scale).
- API: `jobtable_insert`, `jobtable_find`, `jobtable_set_state`,
  `jobtable_foreach`, id generation.
- The state machine: enforce legal transitions (QUEUED→RUNNING→DONE/FAILED, or
  →CANCELLED) and reject illegal ones.
- **Provides:** the single source of in-memory truth that A, C, D all touch.
- **Depends on:** nothing — can start immediately. **Start here.**
- **Done when:** unit tests insert/find/transition jobs with no data races.

## Track C — Scheduler & executor
**Owner:** _Person 3_ · **Files:** `src/policy.[ch]` (scheduler), `src/worker.c` (executor)

- **Scheduler:** pick the next `JOB_QUEUED` job by priority (ties → submit
  order). A worker thread or run loop that pulls jobs when a slot is free.
- **Executor:** `fork` + `exec` (`/bin/sh -c cmd`), apply `nice`, record the
  `pid`, flip the job to `RUNNING`.
- **Reaping:** handle `SIGCHLD` / `waitpid`, capture exit status, flip to
  `DONE`/`FAILED`. No zombies.
- **Provides:** actually runs the work. **Depends on:** B (state changes), and
  must call D to journal `START`/`EXIT` **before** acting (write-ahead).
- **Done when:** submitting `echo hi` runs it and the job ends `DONE` with exit 0.

## Track D — Persistence & crash recovery
**Owner:** _Person 4_ · **Files:** `src/recovery.[ch]` · uses `src/journal.h` (given, unchanged)

- Wrap `journal.h`: on every state change, append the matching journal line
  (section 3 of PROTOCOL.md) and ensure it is `fsync`'d before the actor
  proceeds / before the client hears "OK".
- Write **`apply(const char *line)`** — parse a journal line and mutate the job
  table to replay it. This is what the server calls at startup.
- Startup sequence: `journal_read_open` → loop `journal_next` → `apply` →
  `journal_read_close`, **then** switch to the write handle.
- Recovery policy: jobs left `RUNNING` in the journal (server died mid-run) →
  decide and document (re-queue vs. mark FAILED). Optional: log compaction.
- **Depends on:** B (table it mutates), and the journal grammar it co-owns with A/C.
- **Done when:** kill -9 the server mid-run, restart, and the job table matches
  the journal — this is the graded core of the project.

## Track E — Client, build & test harness
**Owner:** _Person 5_ · **Files:** `src/client.c`, `Makefile`, `tests/`, `.github/`, docs

- The **client** CLI: connect, send a command from argv, print the response
  (`jobserver submit 10 0 echo hello`, `jobserver list`, etc.).
- The **Makefile** / build for all modules; keep everyone compiling together.
- **Tests:** a crash-recovery test (submit jobs → `kill -9` → restart → assert
  state), protocol tests, and a concurrency smoke test. CI in `.github/`.
- Keeps `README.md` and `docs/` honest as the design settles.
- **Depends on:** A's protocol for the client; everyone for integration tests.
- **Done when:** `make && make test` builds and the recovery test passes in CI.

---

## Dependency order / critical path

1. **B** (Job struct) and the **PROTOCOL.md** contracts — unblock everyone.
2. **A** + **D** in parallel (server loop; journal replay).
3. **C** plugs into B/D.
4. **E** integrates and proves recovery end-to-end.

## Suggested milestones

| Milestone | Deliverable |
|-----------|-------------|
| M1 | Contracts frozen; B's job table + unit tests; skeletons compile |
| M2 | A accepts connections and submits to the table; E's client talks to it |
| M3 | C runs and reaps jobs; D journals every transition |
| M4 | Crash-recovery test passes; compaction / edge cases; docs complete |

See [`.github/ISSUES.md`](.github/ISSUES.md) for ready-to-paste GitHub issues,
one per track.
