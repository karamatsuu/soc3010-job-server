#!/bin/sh
# Regression checks in a private directory, independent of the 13 grading rows.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
port=${PORT:-5917}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/worker-check.XXXXXX")
wpid= spid=
cleanup() {
    for pid in "$wpid" "$spid"; do
        [ -z "$pid" ] || kill -TERM "$pid" 2>/dev/null || :
    done
    sleep 0.2
    for pid in "$wpid" "$spid"; do
        [ -z "$pid" ] || kill -KILL "$pid" 2>/dev/null || :
    done
    wait 2>/dev/null || :
    rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM
cd "$tmp"

client() { "$root/client" 127.0.0.1 "$port" "$@"; }
fail() {
    echo "worker check failed: $*" >&2
    cat worker.log server.log >&2
    exit 1
}
wait_for() {
    n=0
    until grep -qF "$2" "$1" 2>/dev/null; do
        n=$((n + 1))
        [ "$n" -lt "$3" ] || fail "waiting for $2"
        sleep 0.1
    done
}

# Make the startup race reproducible without delaying the normal checks.
if nc -z 127.0.0.1 "$port" 2>/dev/null; then
    echo "worker check: port $port is busy, set PORT to a free port" >&2
    exit 2
fi
"$root/worker" 127.0.0.1 "$port" 1 >worker.log 2>&1 & wpid=$!
sleep 0.2
"$root/server" "$port" >server.log 2>&1 & spid=$!
wait_for server.log "server: worker 1 connected, K=1" 20
echo "PASS worker starts before server"

# A valid timeout above the old worker limit used to strand the only slot.
first=$(client submit "echo first" 31536000)
next=$(client submit "echo next" 5)
wait_for server.log "job $next finished: DONE 0" 30
[ "$(client status "$first")" = "$first DONE 0" ] || fail "long timeout"
[ "$(client fetch "$next")" = next ] || fail "next job did not run"
echo "PASS maximum timeout and reuse of the single slot"

# An always-readable pipe must not keep the event loop away from its timer.
busy=$(client submit "cat /dev/zero" 1)
wait_for server.log "job $busy finished: KILLED TIMEOUT" 40
[ "$(client status "$busy")" = "$busy KILLED TIMEOUT" ] || fail "timeout"
client fetch "$busy" > capture
[ "$(wc -c < capture)" -eq 1048576 ] || fail "output limit"
echo "PASS timeout during continuous output and 1 MiB capture limit"
