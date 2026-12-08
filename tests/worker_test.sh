#!/usr/bin/env bash
# tests/worker_test.sh - checks the worker alone, with nc playing the server.
#
#   make worker && bash tests/worker_test.sh [./worker]
#
# Speaks the protocol of docs/PROTOCOL.md section 4 by hand: reads HELLO,
# sends JOB / CANCEL, reads REPORT <id> <len> <state> + <len> bytes.
# Covers what rows 1-6 and 10-12 of the checking script need from the worker,
# plus the server dying. Runs everything on 127.0.0.1. Needs bash and nc.

WORKER=${1:-./worker}
PORT=${PORT:-5917}
PASS=0
FAIL=0
LOG=$(mktemp)
WPID=

ok()   { PASS=$((PASS + 1)); echo "  ok   $*"; }
bad()  { FAIL=$((FAIL + 1)); echo "  FAIL $*"; }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

# --- fake server: nc listening, its stdin/stdout are our coprocess fds ---
start() {                                # start <K>
    coproc FAKE { exec nc -l 127.0.0.1 "$PORT"; }
    sleep 0.3
    "$WORKER" 127.0.0.1 "$PORT" "$1" >"$LOG" 2>&1 &
    WPID=$!
    IN=${FAKE[0]}
    OUT=${FAKE[1]}
}

stop() {
    [ -n "$WPID" ] && kill -TERM "$WPID" 2>/dev/null
    [ -n "$FAKE_PID" ] && kill "$FAKE_PID" 2>/dev/null
    wait 2>/dev/null
    WPID=
}

say()  { printf '%s\n' "$1" >&"$OUT"; }

# read_report <timeout>: sets R_ID R_LEN R_STATE R_BODY; 1 if nothing came
read_report() {
    local head
    R_ID= R_LEN= R_STATE= R_BODY=
    IFS= read -r -t "$1" head <&"$IN" || return 1
    case $head in
    REPORT\ *) ;;
    *) R_STATE="not a REPORT: $head"; return 0 ;;
    esac
    head=${head#REPORT }
    R_ID=${head%% *};  head=${head#* }
    R_LEN=${head%% *}; R_STATE=${head#* }
    if [ "$R_LEN" -gt 0 ]; then
        IFS= read -r -N "$R_LEN" -t 5 R_BODY <&"$IN"
    fi
    return 0
}

alive() { pgrep -xf "$1" >/dev/null; }
zombies() { ps -o stat= --ppid "$1" 2>/dev/null | grep -c '^Z'; }
fds() { ls /proc/"$1"/fd 2>/dev/null | wc -l; }

trap 'stop; rm -f "$LOG"' EXIT
[ -x "$WORKER" ] || { echo "no $WORKER: run make first"; exit 2; }

echo "== start line and HELLO (row 1)"
start 1
IFS= read -r -t 3 hello <&"$IN"
check "worker sends HELLO 1" '[ "$hello" = "HELLO 1" ]'
sleep 0.2
check "start line is exact" \
    '[ "$(head -n1 "$LOG")" = "worker: connected to 127.0.0.1:$PORT, K=1" ]'

echo "== echo hello (row 2)"
say "JOB T12-1 10 echo hello"
read_report 5
check "REPORT T12-1 6 DONE 0" '[ "$R_ID $R_LEN $R_STATE" = "T12-1 6 DONE 0" ]'
check "output is hello\\n" '[ "$R_BODY" = "hello"$'"'"'\n'"'"' ]'

echo "== exit codes and stderr (row 3)"
say "JOB T12-2 10 exit 3"
read_report 5
check "exit 3 -> DONE 3" '[ "$R_STATE" = "DONE 3" ]'
say "JOB T12-3 10 ls /nonexistent"
read_report 5
check "ls /nonexistent -> DONE 2" '[ "$R_STATE" = "DONE 2" ]'
check "stderr captured (No such file)" '[[ $R_BODY == *"No such file"* ]]'
say "JOB T12-4 10 printf 'a b'; echo \"x | y\" | tr x z"
read_report 5
check "sh -c keeps quotes and pipes" '[ "$R_BODY" = "a bz | y"$'"'"'\n'"'"' ]'

echo "== timeout kills the whole group (row 4)"
say "JOB T12-5 2 sleep 107"
sleep 0.5
check "sleep 107 is running" 'alive "sleep 107"'
read_report 5
check "REPORT ... KILLED TIMEOUT" '[ "$R_ID $R_STATE" = "T12-5 KILLED TIMEOUT" ]'
check "sleep 107 is gone" '! alive "sleep 107"'

echo "== cancel a running job (row 5)"
say "JOB T12-6 60 sleep 108"
sleep 1
say "CANCEL T12-6"
read_report 5
check "REPORT ... CANCELLED" '[ "$R_ID $R_STATE" = "T12-6 CANCELLED" ]'
check "sleep 108 is gone" '! alive "sleep 108"'
say "CANCEL T12-6"
say "CANCEL T12-999"
check "cancel of a finished / unknown job is ignored" '! read_report 1'

echo "== limit K=1 (row 6)"
say "JOB T12-7 10 sleep 1"
say "JOB T12-8 10 echo no"
IFS= read -r -t 3 busy <&"$IN"
check "second job while full -> BUSY T12-8" '[ "$busy" = "BUSY T12-8" ]'
read_report 5
check "first job still DONE 0" '[ "$R_ID $R_STATE" = "T12-7 DONE 0" ]'

echo "== big output does not deadlock the pipe"
say "JOB T12-9 20 head -c 300000 /dev/zero | tr '\\0' a"
read_report 10
check "300000 bytes come back" '[ "$R_LEN" = 300000 ] && [ "$R_STATE" = "DONE 0" ]'

echo "== zombies and descriptors (rows 10, 11)"
before=$(fds "$WPID")
for i in $(seq 1 100); do
    say "JOB T12-$((100 + i)) 10 echo hi"
    read_report 5 || break
done
check "100 echo hi jobs all reported" '[ "$R_ID" = "T12-200" ]'
after=$(fds "$WPID")
check "fd count unchanged ($before -> $after)" '[ "$before" = "$after" ]'
check "no zombies" '[ "$(zombies "$WPID")" = 0 ]'

echo "== SIGTERM (row 12)"
say "JOB T12-300 60 sleep 109"
sleep 1
t0=$(date +%s%N)
kill -TERM "$WPID"
read_report 3
check "REPORT ... KILLED SIGNAL 9" '[ "$R_ID $R_STATE" = "T12-300 KILLED SIGNAL 9" ]'
wait "$WPID"; code=$?
ms=$(( ($(date +%s%N) - t0) / 1000000 ))
check "worker exited 0 within 2 s (${ms} ms)" '[ "$code" = 0 ] && [ "$ms" -lt 2000 ]'
check "sleep 109 is gone" '! alive "sleep 109"'
WPID=
stop

echo "== server dies mid-job (row 13 side of the worker)"
start 2
IFS= read -r -t 3 hello <&"$IN"
check "HELLO 2 for K=2" '[ "$hello" = "HELLO 2" ]'
say "JOB T12-400 60 sleep 110"
say "JOB T12-401 60 sleep 111"
sleep 1
check "two jobs at once with K=2" 'alive "sleep 110" && alive "sleep 111"'
{ kill -9 "$FAKE_PID"; wait "$FAKE_PID"; } 2>/dev/null
wait "$WPID"; code=$?
check "worker exits 1 when the server is gone" '[ "$code" = 1 ]'
check "its jobs are killed" '! alive "sleep 110" && ! alive "sleep 111"'
WPID=

echo
echo "passed $PASS, failed $FAIL"
[ "$FAIL" = 0 ]
