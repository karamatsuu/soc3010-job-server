# soc3010-job-server

A crash-safe **job server** for the SOC 3010 Operating Systems term project.

Clients submit shell jobs to a server over TCP; the server queues them, runs
them with `fork`/`exec`, reaps them, and reports status. Every state change is
written to an append-only **journal** (write-ahead log) and `fsync`'d, so if the
server is killed mid-run it rebuilds its exact state on restart by replaying the
journal. The journal layer is provided in
[`include/journal.h`](include/journal.h) and is used **unchanged**.

```
client ──TCP──► server ──┬──► job table (in memory)
                         ├──► scheduler ──► fork/exec ──► reap
                         └──► journal.h (append + fsync)  ◄── replay on startup
```

## Build & run

```bash
make                       # builds the server and client
./jobserver-daemon jobs.log 9000     # start server: journal file, port
./jobserver submit 10 0 echo hello   # submit a job (priority 10, nice 0)
./jobserver list
./jobserver status T12-7
```

## Repo layout

| Path | What |
|------|------|
| `include/journal.h` | **Given.** The write-ahead journal. Do not modify. |
| `docs/PROTOCOL.md` | **Shared contracts:** Job struct, wire protocol, journal grammar. Read first. |
| `PLAN.md` | **Team plan** — the five parallel tracks and who owns what. |
| `src/` | Server, job table, scheduler, executor, recovery, client. |
| `tests/` | Crash-recovery and protocol tests. |
| `.github/ISSUES.md` | One ready-to-file issue per track. |

## Working as a team (5 people)

The work is split into five tracks that can go in parallel once the contracts in
`docs/PROTOCOL.md` are frozen. Full detail in **[PLAN.md](PLAN.md)**:

- **A — Server core & networking** — accept loop, protocol parsing, dispatch.
- **B — Job table & data model** — the `Job` struct, the state machine (start here).
- **C — Scheduler & executor** — pick jobs, `fork`/`exec`, reap children.
- **D — Persistence & recovery** — journal every transition, replay on startup.
- **E — Client, build & tests** — the CLI, Makefile, and the crash-recovery test.

The graded core is **D**: kill the server mid-run, restart, and the state must
match the journal.

> **Note on the DB files:** the CMU 15-445 homework/quiz that were handed over
> with this project are from a different course and are individual assignments,
> so they are intentionally **not** in this public repo.
