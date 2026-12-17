# SOC 3010 term project, team 11. `make` builds exactly: server worker client
CC       = gcc
TEAM     = 11
CPPFLAGS = -DTEAM=$(TEAM)
CFLAGS   = -Wall -Wextra -g -O2
LDLIBS   = -pthread

SERVER_SRC = src/server.c src/jobtable.c src/recovery.c src/policy.c src/proto.c
WORKER_SRC = src/worker.c
CLIENT_SRC = src/client.c src/proto.c
HEADERS    = src/proto.h src/jobtable.h src/recovery.h src/policy.h src/journal.h

all: server worker client

server: $(SERVER_SRC) $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(SERVER_SRC) $(LDLIBS)

worker: $(WORKER_SRC) src/proto.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(WORKER_SRC)

client: $(CLIENT_SRC) src/proto.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(CLIENT_SRC)

# Details 1 §5.4 rows 1-12 + Details 2 row 13
check: all
	sh tests/check.sh

worker-test: all
	sh tests/worker_check.sh

storage-test: all
	sh tests/storage_check.sh

unit-test: tests/unit_test.c src/jobtable.c src/recovery.c src/policy.c src/proto.c $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc -o $@ tests/unit_test.c src/jobtable.c src/recovery.c src/policy.c src/proto.c $(LDLIBS)
	./unit-test

clean:
	rm -f server worker client unit-test
	rm -rf *.dSYM

.PHONY: all check worker-test storage-test unit-test clean
