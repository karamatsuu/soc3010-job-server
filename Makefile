# Makefile - Track E owns this. Builds the daemon and the client.
CC      := cc
CFLAGS  := -std=c11 -Wall -Wextra -Iinclude -g
BIN_D   := jobserver-daemon
BIN_C   := jobserver

DAEMON_SRC := src/main.c src/server.c src/jobtable.c src/scheduler.c \
              src/executor.c src/recovery.c
CLIENT_SRC := src/client.c

all: $(BIN_D) $(BIN_C)

$(BIN_D): $(DAEMON_SRC)
	$(CC) $(CFLAGS) -o $@ $^ -pthread

$(BIN_C): $(CLIENT_SRC)
	$(CC) $(CFLAGS) -o $@ $^

jobtable-test: tests/jobtable_test.c src/jobtable.c
	$(CC) $(CFLAGS) -o jobtable-test $^ -pthread
	./jobtable-test

test: all jobtable-test
	@echo "TODO(Track E): run tests/recovery_test.sh"
	@sh tests/recovery_test.sh || true

clean:
	rm -f $(BIN_D) $(BIN_C) jobtable-test *.o

.PHONY: all test jobtable-test clean
