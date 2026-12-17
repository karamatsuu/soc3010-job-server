#!/bin/sh
# Exercise real output failures without relying on permissions or a full disk.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
port=${PORT:-5918}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/storage-check.XXXXXX")
cd "$tmp"
tmp=$PWD
spid= wpid= cpid=
cleanup() {
    for sig in TERM KILL; do
        for pid in "$cpid" "$wpid" "$spid"; do
            [ -z "$pid" ] || kill -"$sig" "$pid" 2>/dev/null || :
        done
        [ "$sig" != TERM ] || sleep 0.2
    done
    wait 2>/dev/null || :
    rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM
fail() {
    echo "storage check failed: $*" >&2
    cat server.log worker.log client.err jobs.log >&2 2>/dev/null || :
    exit 1
}
wait_exit() {
    n=0
    while kill -0 "$1" 2>/dev/null; do
        n=$((n + 1))
        [ "$n" -lt 50 ] || fail "waiting for $3 to exit"
        sleep 0.1
    done
    rc=0
    wait "$1" || rc=$?
    [ "$rc" -eq "$2" ] || fail "$3 exited with $rc, expected $2"
}
wait_log() {
    n=0
    until grep -qF "$1" server.log; do
        n=$((n + 1))
        [ "$n" -lt 50 ] || fail "waiting for $1"
        sleep 0.1
    done
}
start_server() {
    : >server.log
    "$root/server" "$port" >>server.log 2>&1 & spid=$!
}
start_worker() { "$root/worker" 127.0.0.1 "$port" 1 >worker.log 2>&1 & wpid=$!; }
client() {
    expected=$1
    shift
    "$root/client" 127.0.0.1 "$port" "$@" >reply 2>client.err & cpid=$!
    wait_exit "$cpid" "$expected" "client $1"
    cpid=
}

: >out
start_server
wait_exit "$spid" 1 server
spid=
grep -qF 'out must be a directory' server.log || fail "invalid out path"
echo "PASS server rejects a regular file in place of out/"

# Submit before connecting the worker so the client has its ID before failure.
rm out
start_server
wait_log "listening on port $port"
client 0 submit "printf recovered" 10
id=$(cat reply)
[ "$id" = T11-1 ] || fail "unexpected first job ID"
mkdir "out/$id.out"
start_worker
wait_exit "$spid" 1 server
spid=
wait_exit "$wpid" 1 worker
wpid=
grep -qF "cannot save output for $id" server.log || fail "missing write error"
[ "$(tail -n 1 jobs.log)" = "STATE $id RUNNING" ] || fail "false final state"
echo "PASS failed output publication leaves the job RUNNING in the journal"

rmdir "out/$id.out"
start_server
wait_log "listening on port $port"
client 0 status "$id"
[ "$(cat reply)" = "$id QUEUED" ] || fail "job was not requeued"
start_worker
wait_log "job $id finished: DONE 0"
client 0 fetch "$id"
[ "$(cat reply)" = recovered ] || fail "wrong recovered output"
echo "PASS restart requeues the job and saves its output"

rm "out/$id.out"
client 4 fetch "$id"
[ ! -s reply ] && grep -qF 'output unavailable' client.err || fail "missing output"
echo "PASS missing output returns an error"
