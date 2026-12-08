# Protocol and journal format

Owner: Protocol and client. The client's command line and exit codes are fixed
by Details 1 §5.3; everything on the wire below is ours. Code: `src/proto.[ch]`,
`src/client.c`, the `serve_*` / `handle_*` functions in `src/server.c`,
`src/worker.c`.

## Framing

- TCP, ASCII lines ending in `\n`, at most 4096 bytes (`LINE_MAX_LEN`).
  Every line goes out in one `write`; every reader loops through a buffer
  (`reader` in `proto.c`), because one `read` is not one line.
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
| `CANCEL <id>` | `CANCELLED <id>` · `FINISHED <id>` · `UNKNOWN <id>` |
| `FETCH <id>` | `OUTPUT <id> <len>` + `<len>` bytes · `NOTFINISHED <id>` · `UNKNOWN <id>` |

- `<timeout>` is 1 … 31536000 s, `<priority>` 0 … 9, `<command...>` is the rest
  of the line, byte for byte (one line, at most 3900 bytes).
- `<state>` is one of `QUEUED`, `RUNNING`, `DONE <exit code>`,
  `KILLED TIMEOUT`, `KILLED SIGNAL <n>`, `CANCELLED` — exactly the words the
  client prints after the id.
- `OK <id>` is sent only after the `SUBMIT` line is on disk. `CANCEL` of a
  running job waits (up to 3 s) until the worker has killed it, so the next
  `status` already says `CANCELLED`.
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

- The server sends `RUN` only while the worker has a free slot (`busy < K`).
- `<state>` in `REPORT` is final: `DONE <n>`, `KILLED TIMEOUT`,
  `KILLED SIGNAL <n>` or `CANCELLED`.
- A worker that closes the connection (or dies) puts its `RUNNING` jobs back to
  `QUEUED`; they run again on the next free worker.
- A worker on SIGTERM kills its jobs, reports each as `KILLED SIGNAL 9`
  (best effort) and exits. A worker that loses the server kills its jobs and
  exits.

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
- A job's output file `out/<id>.out` is written and fsync'd before its final
  `STATE` line.
- Restart, in order: replay every line through `apply()` alone; open the
  journal for appending; journal `STATE <id> QUEUED` for every job that was
  `RUNNING` (it runs again from the start); then listen. Ids continue after
  the highest one replayed.
