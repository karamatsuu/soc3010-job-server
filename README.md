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
| Operations and report | Muxammadsodiq Akbarov (duwniy) | `Makefile`, `tests/`, `report.pdf` |

Muxammadsodiq Akbarov (duwniy) also wrote the project's initial server — the TCP
listener, the accept loop, protocol parsing and command dispatch — on the
`track-a-server` branch (commits `4e65902` "part 1: basic tcp listener", `cd73d77`
"fixes", `5aa3239` "final version", Dec 2–4). During integration the team
consolidated on the Details 1/2-compliant server, so that implementation stays on
its branch rather than in `main`.

The same table is section 6 of `report.pdf`; keep the two in step.

## Build and run

Use a trusted lab network. A client can submit arbitrary shell commands,
which run with the worker's permissions. Start one server per working directory.

```bash
make                                  # builds exactly: server worker client
./server 5000 &                       # journal ./jobs.log, output ./out/<id>.out
server_pid=$!
./worker 127.0.0.1 5000 2 &           # K = 2 jobs at once (default 1)
worker_pid=$!
./client 127.0.0.1 5000 submit "echo hello" 10      # prints T11-1
./client 127.0.0.1 5000 status T11-1                # T11-1 DONE 0
./client 127.0.0.1 5000 fetch T11-1                 # hello
./client 127.0.0.1 5000 cancel T11-1                # T11-1 ALREADY FINISHED
kill -TERM "$worker_pid" && wait "$worker_pid"
kill -TERM "$server_pid" && wait "$server_pid"
make clean
```

The example assumes an empty journal. Use the ID printed by `submit` and
repeat `status` until the job finishes before fetching its output.
For two machines, run `make` on both and `./server 5000` on A. On B, set
`A_IP` to A's network address and use `"$A_IP"` in place of `127.0.0.1`
for both the worker and the client.

`submit "<cmd>" <timeout> [priority]` accepts 1–31,536,000 whole seconds
and a priority of 0–9 (default 0). The worker keeps the first 1 MiB of
combined stdout and stderr. Client exit codes are 0 for success, 1 for
already finished or not finished, 2 for unknown ID, 3 for connection failure,
4 for request or protocol errors and 64 for incorrect usage.

## Recovery

Restart the server in the same directory with both `jobs.log` and `out/`
intact. Restart disconnected workers as well. The server requeues jobs
left running in the journal. A command may run more than once, so check
external side effects before retrying a submission after a lost reply.
If a journal or output write fails, the server stops. Resolve the storage
problem before restarting. See [the protocol](docs/PROTOCOL.md) for
cancellation and recovery details.

## Tests

Run `make check` in a disposable checkout with no running server.
**It removes the local `jobs.log` and `out/` before testing.**
The integration suite uses `nc` (netcat) and standard Ubuntu process tools.

```bash
make check                            # sh tests/check.sh: Details 1 §5.4 rows 1-12 + Details 2 row 13
PORT=5055 sh tests/check.sh           # on macOS, where AirPlay holds port 5000
make unit-test                        # job table, state machine, policy
make worker-test                      # delayed startup, long timeout, continuous output (PORT=5917)
make storage-test                     # output failures, replay and fetch errors (PORT=5918)
```

`check.sh` prints one PASS/FAIL line per row and keeps logs in a temporary
directory. The worker and storage tests each use a private temporary directory.

## Layout

| Path | What |
|------|------|
| `src/server.c` | Accepts clients and workers on one port; job table, dispatch, journal. |
| `src/worker.c` | Connects to the server, runs up to K jobs, kills by process group. |
| `src/client.c` | One request, one answer, exit. |
| `src/journal.h` | **Given.** Write-ahead journal. Do not modify. |
| `docs/PROTOCOL.md` | Wire format and journal line format. |
| `src/policy.c` | Priority aging and tie-breaking. |
| `src/jobtable.c`, `src/recovery.c` | State transitions, journal replay and locking. |
| `tests/` | `check.sh` (13 rows), `unit_test.c`, `worker_check.sh` and `storage_check.sh`. |
| `report.pdf` | Design, protocol, scheduling trace, recovery, failure analysis and owners. |
