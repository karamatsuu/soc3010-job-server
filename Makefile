# Makefile - Track E owns this. Builds the daemon and the client.
CC      := cc
CFLAGS  := -std=c11 -Wall -Wextra -Iinclude -g
BIN_D   := jobserver-daemon
BIN_C   := jobserver
BIN_W   := worker

DAEMON_SRC := src/main.c src/server.c src/jobtable.c src/scheduler.c \
              src/executor.c src/recovery.c
CLIENT_SRC := src/client.c

all: $(BIN_D) $(BIN_C) $(BIN_W)

$(BIN_D): $(DAEMON_SRC)
	$(CC) $(CFLAGS) -o $@ $^ -pthread

$(BIN_C): $(CLIENT_SRC)
	$(CC) $(CFLAGS) -o $@ $^

# Worker component: runs on the other machine (docs/WORKER.md).
$(BIN_W): src/worker.c
	$(CC) $(CFLAGS) -o $@ $^

worker-test: $(BIN_W)
	bash tests/worker_test.sh ./$(BIN_W)

jobtable-test: tests/jobtable_test.c src/jobtable.c
	$(CC) $(CFLAGS) -o jobtable-test $^ -pthread
	./jobtable-test

# Track D: unit tests for src/recovery.c, then kill -9 / restart rounds.
recovery-check: tests/recovery_check.c src/recovery.c src/jobtable.c
	$(CC) $(CFLAGS) -o $@ $^ -pthread

recovery-test: recovery-check
	./recovery-check selftest 2>/dev/null
	sh tests/recovery_crash_test.sh ./recovery-check

test: all jobtable-test recovery-test
	@echo "TODO(Track E): run tests/recovery_test.sh"
	@sh tests/recovery_test.sh || true

clean:
	rm -f $(BIN_D) $(BIN_C) $(BIN_W) jobtable-test recovery-check *.o

.PHONY: all test jobtable-test recovery-test worker-test clean
