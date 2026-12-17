# Protocol and journal format

Owner: Protocol and client. The client's command line and exit codes are fixed
by Details 1 §5.3; everything on the wire below is ours. Code: `src/proto.[ch]`,
`src/client.c`, the `serve_*` / `handle_*` functions in `src/server.c`,
`src/worker.c`.

## Framing

- TCP, ASCII lines ending in `\n`, at most 4096 bytes (`LINE_MAX_LEN`).
  Readers buffer partial lines and preserve bytes for the next message.
  The server and client loop over partial writes. The worker keeps outgoing
  frames in FIFO order and resumes partial writes on `POLLOUT`, so a slow
  server cannot block the worker's timeout and cancellation checks.
- Two messages carry raw bytes after the line: `OUTPUT` and `REPORT`. The line
  gives the byte count, the bytes follow with nothing added. That is how the
  answer to `fetch` ends: after exactly `<len>` bytes, so output without a
  final newline (or with blank lines) arrives unchanged.
- Output is kept up to 1 MiB per job (`OUTPUT_LIMIT`); more is cut off.
- One port for everyone. The first line decides: `HELLO <K>` is a worker and
  the connection stays open; anything else is one client request, one answer,
  close. A connection that sends nothing for 30 s is closed
  (`FIRST_LINE_TIMEOUT`), and a silent client never blocks anyone else
  (one thread per connection).

## Client → server (one request per connection)

| Request | Answers |
|---------|---------|
| `SUBMIT <timeout> <priority> <command...>` | `OK <id>` · `ERR <reason>` |
| `STATUS <id>` | `STATE <id> <state>` · `UNKNOWN <id>` |
| `CANCEL <id>` | `CANCELLED <id>` · `FINISHED <id>` · `UNKNOWN <id>` · `ERR cancellation unconfirmed` |
| `FETCH <id>` | `OUTPUT <id> <len>` + `<len>` bytes · `NOTFINISHED <id>` · `UNKNOWN <id>` · `ERR output unavailable` |

- `<timeout>` is 1 … 31536000 s, `<priority>` 0 … 9, `<command...>` is the rest
  of the line, byte for byte (one line, at most 3900 bytes).
- `<state>` is one of `QUEUED`, `RUNNING`, `DONE <exit code>`,
  `KILLED TIMEOUT`, `KILLED SIGNAL <n>`, `CANCELLED` — exactly the words the
  client prints after the id.
- The server sends `OK <id>` only after recording `SUBMIT` on disk. A lost
  reply leaves the outcome uncertain. Retrying can submit a second job.
- A queued job can be cancelled immediately. For a running job the server
  waits for confirmation with a 3 s deadline. If the job finishes first,
  the reply is `FINISHED`. A timeout or lost worker connection returns
  `ERR cancellation unconfirmed` (exit 4). A late report may still arrive.
- A valid empty file gives `OUTPUT <id> 0`. Missing or unreadable output
  gives `ERR output unavailable` (exit 4).
- Any unrecognised request gets `ERR unknown request`.

What the client prints (Details 1 §5.3):

| Answer | stdout (first line) | stderr | exit |
|--------|---------------------|--------|------|
| `OK T11-7` | `T11-7` | | 0 |
| `STATE T11-7 DONE 0` | `T11-7 DONE 0` | | 0 |
| `CANCELLED T11-7` | `T11-7 CANCELLED` | | 0 |
| `FINISHED T11-7` | `T11-7 ALREADY FINISHED` | | 1 |
| `OUTPUT T11-7 <len>` | the `<len>` bytes, nothing added | | 0 |
| `NOTFINISHED T11-7` | nothing | `T11-7 NOT FINISHED` | 1 |
| `UNKNOWN T12-99` | `T12-99 UNKNOWN` | | 2 |
| no connection | nothing | `client: cannot connect to <host>:<port>` | 3 |
| `ERR …` or a garbled answer | nothing | `client: …` | 4 |
| bad command line | nothing | `client: …` / usage | 64 |

## Worker ↔ server (one long connection)

| Message | Direction | Meaning |
|---------|-----------|---------|
| `HELLO <K>` | worker → server | I run up to K jobs at once (1 … 1024). |
| `RUN <id> <timeout> <command...>` | server → worker | Start this job now. |
| `CANCEL <id>` | server → worker | Kill this job's process group. |
| `REPORT <id> <len> <state>` + `<len>` bytes | worker → server | The job ended: final state and its captured output. |
| `BUSY <id>` | worker → server | The worker could not start this job. |
| `ERR <reason>` | server → worker | Registration failed (invalid K or worker limit). |

- The server sends `RUN` only while the worker has a free slot (`busy < K`).
  The worker also accepts the older spelling `JOB`. A slot stays occupied
  until the complete report has been sent.
- `<state>` in `REPORT` is final: `DONE <n>`, `KILLED TIMEOUT`,
  `KILLED SIGNAL <n>` or `CANCELLED`.
- On `BUSY` the server requeues the job unless cancellation is pending.
  It pauses dispatch to that worker until another report arrives. If the
  worker has no outstanding jobs, the server closes that connection.
- On disconnect, the server requeues running jobs. For a pending cancellation
  it records `CANCELLED` to prevent redispatch, but cannot confirm that the
  remote process stopped. Pending requests exist only in memory until a
  final state is recorded.
- On SIGTERM the worker kills active process groups and tries to send
  remaining reports within one shared 1.5 s shutdown window. A worker
  that loses its server kills its jobs and exits.

## Journal lines (`jobs.log`, through `src/journal.h`)

```
SUBMIT T11-7 10 0 sort big.txt      id, timeout, priority, command
STATE T11-7 RUNNING                 id, new state (same words as STATE above)
STATE T11-7 DONE 0
```

- Every change goes through `record()` in `src/recovery.c`: append the line
  (fsync'd by `journal_append`), then `apply()` it to the table, then answer.
  The table mutex is held across both, so file order is change order.
- `apply()` is the only function that changes the job table; it never writes
  the journal. A line it does not understand, or an illegal transition, is
  skipped and counted.
- Before recording the final state the server writes and syncs a temporary
  file, renames it to `out/<id>.out` and syncs the output directory.
  A failed output write or uncertain journal append stops the server.
- The server holds an exclusive lock on `jobs.log` from before replay until
  exit. It replays complete records without appending them, opens the journal
  for append (trimming a torn tail), records `QUEUED` for jobs left `RUNNING`
  and then starts listening. Read or allocation failures abort recovery.
  New IDs follow the highest recovered number, up to 1,000,000.
- Requeued commands start from the beginning. Side effects may repeat if a
  command ran before its final state reached the journal.
