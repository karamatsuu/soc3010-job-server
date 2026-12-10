# soc3010-job-server

SOC 3010 Operating Systems term project: a small distributed job runner.
A client submits a shell command to the server over TCP; the server queues it
and hands it to a worker, which runs it with `fork`/`exec` under `/bin/sh -c`,
captures its output, enforces the timeout and reports the result. Every change
of state is written to an append-only journal (`src/journal.h`, given, used
unchanged) before it is applied, so a server killed with `kill -9` rebuilds its
job table on restart.

**Team 11** — job ids are `T11-1`, `T11-2`, … (`TEAM` in the `Makefile`).

**Team leader:** Karamat Abatbaev (karamatsuu)

| Component | Owner | Files |
|-----------|-------|-------|
| Protocol and client | Temurmalik Irgashev (temur023) | `src/proto.[ch]`, `src/client.c`, `docs/PROTOCOL.md` |
| Scheduler and policy | Karamat Abatbaev (karamatsuu) | `src/policy.[ch]`, dispatch in `src/server.c` |
| Worker and limits | Hojiakbar Xakimov (86Hoji) | `src/worker.c` |
| Durability and recovery | Arslan Djemilov (arslan15114) | `src/jobtable.[ch]`, `src/recovery.[ch]`, `src/journal.h` |
| Operations and report | Muxammadsodiq Akbarov (duwniy) | `Makefile`, `tests/`, `report.pdf`, `docs/report.html` |

The same table is section 6 of `report.pdf`; keep the two in step.

## Build and run

```bash
make                                  # builds exactly: server worker client
./server 5000 &                       # journal ./jobs.log, output ./out/<id>.out
./worker 127.0.0.1 5000 2 &           # K = 2 jobs at once (default 1)
./client 127.0.0.1 5000 submit "echo hello" 10      # prints T11-1
./client 127.0.0.1 5000 status T11-1                # T11-1 DONE 0
./client 127.0.0.1 5000 fetch T11-1                 # hello
./client 127.0.0.1 5000 cancel T11-1                # T11-1 ALREADY FINISHED
make clean
```

`submit "<cmd>" <timeout> [priority]` takes a timeout in whole seconds (at
least 1) and an optional priority 0–9 (default 0). Exit codes: 0 ok,
1 already finished / not finished, 2 unknown id, 3 cannot connect.

## Tests

```bash
make check                            # sh tests/check.sh: Details 1 §5.4 rows 1-12 + Details 2 row 13
PORT=5055 sh tests/check.sh           # on macOS, where AirPlay holds port 5000
make unit-test                        # job table, state machine, policy
```

`check.sh` starts from an empty `jobs.log` and `out/`, prints one PASS/FAIL line
per row and keeps all logs in a temp directory.

## Layout

| Path | What |
|------|------|
| `src/server.c` | Accepts clients and workers on one port; job table, dispatch, journal. |
| `src/worker.c` | Connects to the server, runs up to K jobs, kills by process group. |
| `src/client.c` | One request, one answer, exit. |
| `src/journal.h` | **Given.** Write-ahead journal. Do not modify. |
| `docs/PROTOCOL.md` | Wire format and journal line format. |
| `docs/report.html` | Source of `report.pdf`. |
| `tests/` | `check.sh` (13 rows) and `unit_test.c`. |
