# Ready-to-file issues (one per track)

Paste each block into a new GitHub issue and assign the owner. Labels in
brackets.

---
**[track-b] Job table & data model**  `good first issue`
Implement the thread-safe `Job` table and state machine in `src/jobtable.c`
per `include/jobtable.h` and `docs/PROTOCOL.md` §1. Unit-test insert/find/
transition. *Blocks everyone — do first.*

---
**[track-a] Server core & networking**
Implement the accept loop, line protocol, and dispatch in `src/server.c`
per `docs/PROTOCOL.md` §2. Depends on: track-b, track-d signatures.

---
**[track-c] Scheduler & executor**
Priority scheduling + `fork`/`exec` + SIGCHLD reaping in `src/scheduler.c`
and `src/executor.c`. Must journal START/EXIT before acting. Depends on: track-b, track-d.

---
**[track-d] Persistence & crash recovery**
Journal every transition and implement `apply()` replay in `src/recovery.c`
using the given `include/journal.h`, per `docs/PROTOCOL.md` §3. *Graded core.*
Depends on: track-b.

---
**[track-e] Client, build & tests**
Client CLI (`src/client.c`), Makefile, and the crash-recovery test
(`tests/recovery_test.sh`) + CI. Depends on: track-a protocol, all for integration.
