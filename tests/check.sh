#!/bin/sh
# Details 1 §5.4 rows 1-12 and Details 2 row 13, unattended.
#   sh tests/check.sh              (PORT=5055 sh tests/check.sh if 5000 is taken)
# On Linux every row runs as written. On other systems the Linux-only probes
# (/proc, ps --ppid, pgrep -c, the exit code of GNU ls) use marked stand-ins.

cd "$(dirname "$0")/.." || exit 1
export LC_ALL=C     # row 3 compares the English ls error
PORT=${PORT:-5000}
PFX=T${TEAM:-11}
HOST=127.0.0.1
C="./client $HOST $PORT"
OS=$(uname -s)
LOG=$(mktemp -d "${TMPDIR:-/tmp}/check.XXXXXX") || exit 1
PASS=0
FAIL=0
SPID=
WPID=
NCPID=

ok()  { PASS=$((PASS + 1)); printf 'row %2s PASS  %s\n' "$1" "$2"; }
bad() { FAIL=$((FAIL + 1)); printf 'row %2s FAIL  %s\n' "$1" "$2"; }

valid_id() {
    case $1 in "$PFX"-[1-9]*) ;; *) return 1 ;; esac
    case ${1#*-} in *[!0-9]*) return 1 ;; esac
}

# A plausible-looking line on a failed client call must not pass a row.
cl() {
    $C "$@" > "$LOG/out" 2>> "$LOG/client.log"; RC=$?
    LINE=$(head -n 1 "$LOG/out")
    if [ "$RC" -ne 0 ] || { [ "$1" = submit ] && ! valid_id "$LINE"; }; then
        printf '%s: exit %s, stdout %s\n' "$*" "$RC" "$LINE" >> "$LOG/client.log"
        LINE=
        return 1
    fi
}

alive() {
    kill -0 "$1" 2> /dev/null || return 1
    st=$(ps -o stat= -p "$1" 2> /dev/null | tr -d ' ')
    case $st in Z*) return 1 ;; *) return 0 ;; esac
}

wait_dead() {   # pid seconds
    n=0
    while alive "$1" && [ $n -lt $(($2 * 10)) ]; do sleep 0.1; n=$((n + 1)); done
    ! alive "$1"
}

wait_line() {   # file text seconds
    n=0
    while ! grep -qxF "$2" "$1" 2> /dev/null && [ $n -lt $(($3 * 10)) ]; do
        sleep 0.1; n=$((n + 1))
    done
    grep -qxF "$2" "$1" 2> /dev/null
}

wait_final() {  # id seconds
    end=$(($(date +%s) + $2))
    while :; do
        cl status "$1" || return 1
        case $LINE in "$1 QUEUED"|"$1 RUNNING") ;; *) return 0 ;; esac
        [ "$(date +%s)" -ge $end ] && return 1
        sleep 0.2
    done
}

# pgrep exits 1 for no match, 2 or 3 for a probe error.
no_matches() {
    pgrep -xf "$1" > /dev/null
    [ "$?" -eq 1 ]
}

count_exact() {
    if [ "$OS" = Linux ]; then
        pgrep -xfc "$1" || [ "$?" -eq 1 ]
    else
        found=$(pgrep -xf "$1") || [ "$?" -eq 1 ] || return 1
        printf '%s\n' "$found" | grep -c . || [ "$?" -eq 1 ]
    fi
}

fd_count() {
    if [ "$OS" = Linux ]; then ls /proc/"$1"/fd | wc -l | tr -d ' '
    else lsof -p "$1" 2> /dev/null | wc -l | tr -d ' '; fi
}

zombies_of() {
    if [ "$OS" = Linux ]; then
        # No children gives just the header and exit code 1 on procps.
        listing=$(ps -o pid,ppid,stat,comm --ppid "$1")
        [ -n "$listing" ] || return 1
    else
        listing=$(ps -A -o pid=,ppid=,stat=,comm=) || return 1
    fi
    printf '%s\n' "$listing" | awk -v p="$1" '$2 == p && $3 ~ /^Z/ {n++} END {print n+0}'
}

# A timed-out shutdown is a failure. Reap the child without making the
# next row wait forever for a process that ignored TERM.
reap_within() {
    if ! wait_dead "$1" "$2"; then
        kill -KILL "$1" 2> /dev/null
        wait "$1" 2> /dev/null
        return 1
    fi
    wait "$1" 2> /dev/null || [ "${3:-}" = crash ]
}

stop() {
    [ -n "$1" ] || return 0
    kill -TERM "$1" 2> /dev/null
    reap_within "$1" 4
}

cleanup() {
    [ -n "$NCPID" ] && kill "$NCPID" 2> /dev/null
    stop "$WPID"
    stop "$SPID"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

command -v nc >/dev/null || { echo "check: nc is required for row 8" >&2; exit 2; }
if nc -z "$HOST" "$PORT" 2> /dev/null; then
    echo "check: port $PORT is already in use; try PORT=5055 sh tests/check.sh"
    exit 2
fi
echo "check: $OS, port $PORT, logs in $LOG"
echo "check: starting clean (removing jobs.log and out/)"
rm -f jobs.log && rm -rf out || exit 1

# ---- 1: make; ./server 5000 &; ./worker 127.0.0.1 5000 1 &
if ! make > "$LOG/make.log" 2>&1 || [ ! -x server ] || [ ! -x worker ] || [ ! -x client ]; then
    bad 1 "build failed (see $LOG/make.log)"
    exit 1
fi
./server "$PORT" > "$LOG/server.log" 2>&1 & SPID=$!
./worker "$HOST" "$PORT" 1 > "$LOG/worker.log" 2>&1 & WPID=$!
if wait_line "$LOG/server.log" "server: listening on port $PORT" 2 &&
   wait_line "$LOG/worker.log" "worker: connected to $HOST:$PORT, K=1" 2 &&
   alive "$SPID" && alive "$WPID"; then
    ok 1 "three executables; both start lines printed"
else
    bad 1 "server or worker failed to start (see $LOG/server.log, worker.log)"
    exit 1
fi

# ---- 2: submit "echo hello" 10; 2 s later status; fetch
cl submit "echo hello" 10; id=$LINE
sleep 2
cl status "$id"; s=$LINE
cl fetch "$id"; f=$LINE
if [ "$s" = "$id DONE 0" ] && [ "$f" = hello ]; then
    ok 2 "$id; $s; $f"
else
    bad 2 "id '$id', status '$s', fetch '$f'"
fi

# ---- 3: "exit 3" and "ls /nonexistent"; status and fetch of both
LS_CODE=2
if [ "$OS" != Linux ]; then
    ls /nonexistent > /dev/null 2>&1; LS_CODE=$?
fi
cl submit "exit 3" 10; a=$LINE
cl submit "ls /nonexistent" 10; b=$LINE
wait_final "$a" 5; wait_final "$b" 5
cl status "$a"; sa=$LINE
cl status "$b"; sb=$LINE
$C fetch "$a" > "$LOG/fetch3a" 2>> "$LOG/client.log"; ra=$?
$C fetch "$b" > "$LOG/fetch3b" 2>> "$LOG/client.log"; rb=$?
if [ "$ra" -eq 0 ] && [ "$rb" -eq 0 ] && [ ! -s "$LOG/fetch3a" ] &&
   [ "$sa" = "$a DONE 3" ] && [ "$sb" = "$b DONE $LS_CODE" ] &&
   grep -q "No such file" "$LOG/fetch3b"; then
    ok 3 "$sa; $sb; output has 'No such file'"
else
    bad 3 "'$sa', '$sb' (want DONE 3, DONE $LS_CODE + 'No such file')"
fi
[ "$OS" != Linux ] && echo "        (non-Linux: ls exits $LS_CODE here, Ubuntu expects 2)"

# ---- 4: submit "sleep 100" 2; 4 s later status; pgrep -xf "sleep 100"
cl submit "sleep 100" 2; id=$LINE
sleep 4
cl status "$id"; s=$LINE
if [ "$s" = "$id KILLED TIMEOUT" ] && no_matches "sleep 100"; then
    ok 4 "$s; pgrep finds nothing"
else
    bad 4 "status '$s', pgrep: $(pgrep -xf 'sleep 100' | tr '\n' ' ')"
fi

# ---- 5: submit "sleep 30" 60; 1 s later status; cancel; status; pgrep
cl submit "sleep 30" 60; id=$LINE
sleep 1
cl status "$id"; s1=$LINE
cl cancel "$id"; c=$LINE
cl status "$id"; s2=$LINE
if [ "$s1" = "$id RUNNING" ] && [ "$c" = "$id CANCELLED" ] &&
   [ "$s2" = "$id CANCELLED" ] && no_matches "sleep 30"; then
    ok 5 "RUNNING; CANCELLED; CANCELLED; nothing running"
else
    bad 5 "'$s1' / '$c' / '$s2' / pgrep: $(pgrep -xf 'sleep 30' | tr '\n' ' ')"
fi

# ---- 6: K = 1, three "sleep 3" back to back; count every 0.5 s
cl submit "sleep 3" 10; i1=$LINE
cl submit "sleep 3" 10; i2=$LINE
cl submit "sleep 3" 10; i3=$LINE
max=0
all=0
end=$(($(date +%s) + 12))
while [ "$(date +%s)" -le $end ]; do
    n=$(count_exact "sleep 3") || { all=0; break; }
    [ "$n" -gt $max ] && max=$n
    all=1
    for id in "$i1" "$i2" "$i3"; do
        cl status "$id"
        [ "$LINE" = "$id DONE 0" ] || all=0
    done
    [ $all = 1 ] && break
    sleep 0.5
done
if [ $max -eq 1 ] && [ $all = 1 ]; then
    ok 6 "max $max running at once; all three DONE 0 within 12 s"
else
    bad 6 "max running $max, all DONE: $all"
fi

# Start concurrent clients, collect their first lines and reap every child.
# A blocked client must not survive the two-second submission check.
submit_batch() {  # command count
    pids=
    i=1
    while [ "$i" -le "$2" ]; do
        $C submit "$1" 10 > "$LOG/batch.$i" 2>> "$LOG/client.log" &
        pids="$pids $!"
        i=$((i + 1))
    done
    n=0
    while [ "$n" -lt 20 ]; do
        [ "$(grep -l '^T' "$LOG"/batch.* 2>/dev/null | wc -l)" -eq "$2" ] && break
        sleep 0.1; n=$((n + 1))
    done
    success=yes
    for pid in $pids; do
        [ "$n" -lt 20 ] || kill "$pid" 2>/dev/null
        wait "$pid" 2>/dev/null || success=no
    done
    ids=$(awk 'FNR == 1' "$LOG"/batch.*)
    rm -f "$LOG"/batch.*
    uniq=$(printf '%s\n' "$ids" | sort -u | grep -Ec "^$PFX-[1-9][0-9]*$")
    [ "$success" = yes ] && [ "$uniq" -eq "$2" ]
}

# ---- 7: eight clients in the same second, each submit "sleep 2" 10
all=0
if submit_batch "sleep 2" 8; then
    end=$(($(date +%s) + 25))
    while [ "$(date +%s)" -le $end ]; do
        all=1
        for id in $ids; do
            cl status "$id"
            [ "$LINE" = "$id DONE 0" ] || all=0
        done
        [ $all = 1 ] && break
        sleep 1
    done
fi
if [ "$uniq" -eq 8 ] && [ $all = 1 ]; then
    ok 7 "eight different ids within 2 s; all eight DONE 0 within 25 s"
else
    bad 7 "$uniq different ids, all DONE: $all"
fi

# ---- 8: a silent nc connection; meanwhile submit "echo x" 10
mkfifo "$LOG/ncin" || exit 1
nc "$HOST" "$PORT" <> "$LOG/ncin" > /dev/null 2>&1 & NCPID=$!
sleep 0.5
if submit_batch "echo x" 1 && alive "$NCPID"; then
    ok 8 "submit got $ids within 2 s while nc said nothing"
else
    bad 8 "no id within 2 s (nc alive: $(alive "$NCPID" && echo yes || echo no))"
fi
stop "$NCPID"; NCPID=

# ---- 9: status T12-99999 (our team's prefix)
LINE=$($C status "$PFX-99999" 2>> "$LOG/client.log"); RC=$?
if [ "$LINE" = "$PFX-99999 UNKNOWN" ] && [ $RC -eq 2 ]; then
    ok 9 "$LINE, exit code 2"
else
    bad 9 "'$LINE', exit code $RC"
fi

# ---- 10: ps -o pid,ppid,stat,comm --ppid <worker pid>
z=$(zombies_of "$WPID")
if alive "$WPID" && [ "$z" = 0 ]; then
    ok 10 "no child of the worker in state Z"
else
    bad 10 "$z zombie(s); worker alive: $(alive "$WPID" && echo yes || echo no)"
fi

# ---- 11: open descriptors of server and worker, before and after 100 jobs
sleep 1
fs1=$(fd_count "$SPID"); fw1=$(fd_count "$WPID")
i=0
ids=
while [ $i -lt 100 ]; do
    if cl submit "echo hi" 10; then
        ids="$ids $LINE"
        last=$LINE
    fi
    i=$((i + 1))
done
# K=1, equal priorities: the last submitted job runs last. Check every
# earlier result too, so a missing job cannot make the leak test pass.
finished=0
if [ -n "$ids" ] && wait_final "$last" 60 && [ "$LINE" = "$last DONE 0" ]; then
    for id in $(printf '%s\n' $ids | sort -u); do
        if cl status "$id" && [ "$LINE" = "$id DONE 0" ] && cl fetch "$id" && [ "$LINE" = hi ]; then
            finished=$((finished + 1))
        fi
    done
fi
sleep 1
fs2=$(fd_count "$SPID"); fw2=$(fd_count "$WPID")
if [ "$finished" -eq 100 ] && [ "$fs1" = "$fs2" ] && [ "$fw1" = "$fw2" ] &&
   [ "${fs1:-0}" -gt 0 ] && [ "${fw1:-0}" -gt 0 ]; then
    ok 11 "100 results; server $fs1 -> $fs2, worker $fw1 -> $fw2"
else
    bad 11 "$finished/100 results, server $fs1 -> $fs2, worker $fw1 -> $fw2"
fi
[ "$OS" != Linux ] && echo "        (non-Linux: lsof -p instead of /proc/<pid>/fd)"

# ---- 12: SIGTERM to the worker mid-job, then to the server, then restart
cl submit "sleep 30" 60; id=$LINE
sleep 1
kill -TERM "$WPID"
sleep 2
cl status "$id"; s=$LINE
worker_gone=no
sleep_gone=no
no_matches "sleep 30" && sleep_gone=yes
z=$(zombies_of "$WPID")
reap_within "$WPID" 0 && worker_gone=yes
WPID=
kill -TERM "$SPID"
server_gone=no
reap_within "$SPID" 2 && server_gone=yes
./server "$PORT" > "$LOG/server12.log" 2>&1 & SPID=$!
restarted=no
wait_line "$LOG/server12.log" "server: listening on port $PORT" 2 &&
    ! grep -q "Address already in use" "$LOG/server12.log" && restarted=yes
if [ "$s" = "$id KILLED SIGNAL 9" ] && [ "$sleep_gone" = yes ] &&
   [ $worker_gone = yes ] && [ "$z" = 0 ] && [ $server_gone = yes ] &&
   [ $restarted = yes ]; then
    ok 12 "$s; worker exited, no zombies; server exited, new one listening"
else
    bad 12 "status '$s', sleep gone $sleep_gone, worker gone $worker_gone, zombies $z, server gone $server_gone, restart $restarted"
fi

# ---- 13: kill -9 the server mid-job; nothing accepted is lost
stop "$SPID"; SPID=
rm -f jobs.log || exit 1
./server "$PORT" > "$LOG/server13a.log" 2>&1 & SPID=$!
./worker "$HOST" "$PORT" 1 > "$LOG/worker13a.log" 2>&1 & WPID=$!
started=yes
wait_line "$LOG/server13a.log" "server: listening on port $PORT" 2 &&
    wait_line "$LOG/worker13a.log" "worker: connected to $HOST:$PORT, K=1" 2 || started=no
cl submit "echo a" 10; A=$LINE
sleep 2
cl submit "sleep 4" 20; B=$LINE
cl submit "echo c" 10; Cid=$LINE
sleep 1
stopped=yes
kill -9 "$SPID" || stopped=no
kill -TERM "$WPID" 2> /dev/null
reap_within "$SPID" 5 crash || stopped=no
reap_within "$WPID" 5 crash || stopped=no
./server "$PORT" > "$LOG/server13b.log" 2>&1 & SPID=$!
wait_line "$LOG/server13b.log" "server: listening on port $PORT" 2 || started=no
./worker "$HOST" "$PORT" 1 > "$LOG/worker13b.log" 2>&1 & WPID=$!
sleep 12
grep -qxF "worker: connected to $HOST:$PORT, K=1" "$LOG/worker13b.log" || started=no
cl status "$A"; sa=$LINE
cl status "$B"; sb=$LINE
cl status "$Cid"; sc=$LINE
cl fetch "$A"; fa=$LINE
cl fetch "$Cid"; fc=$LINE
cl submit "echo d" 10; D=$LINE
if [ "$started" = yes ] && [ "$stopped" = yes ] &&
   [ "$A" != "$B" ] && [ "$A" != "$Cid" ] && [ "$B" != "$Cid" ] &&
   [ "$sa" = "$A DONE 0" ] && [ "$sb" = "$B DONE 0" ] && [ "$sc" = "$Cid DONE 0" ] &&
   [ "$fa" = a ] && [ "$fc" = c ] && [ -n "$D" ] &&
   [ "$D" != "$A" ] && [ "$D" != "$B" ] && [ "$D" != "$Cid" ]; then
    ok 13 "$sa; $sb; $sc; a; c; D = $D"
else
    bad 13 "started: $started, stopped: $stopped, '$sa' '$sb' '$sc' fetch '$fa' '$fc' D '$D'"
fi

echo "check: $PASS/13 rows passed (logs in $LOG)"
[ $FAIL -eq 0 ]
