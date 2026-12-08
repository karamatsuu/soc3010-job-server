#!/bin/sh
# Details 1 §5.4 rows 1-12 and Details 2 row 13, unattended.
#   sh tests/check.sh              (PORT=5055 sh tests/check.sh if 5000 is taken)
# On Linux every row runs as written. On other systems the Linux-only probes
# (/proc, ps --ppid, pgrep -c, the exit code of GNU ls) use marked stand-ins.

cd "$(dirname "$0")/.." || exit 1
PORT=${PORT:-5000}
HOST=127.0.0.1
C="./client $HOST $PORT"
OS=$(uname -s)
LOG=$(mktemp -d "${TMPDIR:-/tmp}/check.XXXXXX")
PASS=0
FAIL=0
SPID=
WPID=
NCPID=

ok()  { PASS=$((PASS + 1)); printf 'row %2s PASS  %s\n' "$1" "$2"; }
bad() { FAIL=$((FAIL + 1)); printf 'row %2s FAIL  %s\n' "$1" "$2"; }

# cl <client args>: LINE = first line of stdout, RC = exit code
cl() { "$@" > "$LOG/out" 2> /dev/null; RC=$?; LINE=$(head -n 1 "$LOG/out"); }

alive() {
    st=$(ps -o stat= -p "$1" 2> /dev/null | tr -d ' ')
    case $st in ''|Z*) return 1 ;; *) return 0 ;; esac
}

wait_dead() {   # pid seconds
    n=0
    while alive "$1" && [ $n -lt $(($2 * 10)) ]; do sleep 0.1; n=$((n + 1)); done
    ! alive "$1"
}

wait_line() {   # file text seconds
    n=0
    while ! grep -qF "$2" "$1" 2> /dev/null && [ $n -lt $(($3 * 10)) ]; do
        sleep 0.1; n=$((n + 1))
    done
    grep -qF "$2" "$1" 2> /dev/null
}

wait_final() {  # id seconds
    end=$(($(date +%s) + $2))
    while :; do
        cl $C status "$1"
        case $LINE in *" QUEUED"|*" RUNNING") ;; *) return 0 ;; esac
        [ "$(date +%s)" -ge $end ] && return 1
        sleep 0.2
    done
}

count_exact() {
    if [ "$OS" = Linux ]; then pgrep -xfc "$1"
    else pgrep -xf "$1" | wc -l | tr -d ' '; fi
}

fd_count() {
    if [ "$OS" = Linux ]; then ls /proc/"$1"/fd | wc -l | tr -d ' '
    else lsof -p "$1" 2> /dev/null | wc -l | tr -d ' '; fi
}

zombies_of() {
    if [ "$OS" = Linux ]; then
        ps -o pid,ppid,stat,comm --ppid "$1" | awk 'NR > 1 && $3 ~ /^Z/' | wc -l | tr -d ' '
    else
        ps -A -o pid=,ppid=,stat=,comm= | awk -v p="$1" '$2 == p && $3 ~ /^Z/' | wc -l | tr -d ' '
    fi
}

stop() {
    [ -n "$1" ] || return 0
    kill -TERM "$1" 2> /dev/null
    wait_dead "$1" 4
    wait "$1" 2> /dev/null
}

cleanup() {
    [ -n "$NCPID" ] && kill "$NCPID" 2> /dev/null
    stop "$WPID"
    stop "$SPID"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

if nc -z "$HOST" "$PORT" 2> /dev/null; then
    echo "check: port $PORT is already in use; try PORT=5055 sh tests/check.sh"
    exit 2
fi
echo "check: $OS, port $PORT, logs in $LOG"
echo "check: starting clean (removing jobs.log and out/)"
rm -f jobs.log
rm -rf out

# ---- 1: make; ./server 5000 &; ./worker 127.0.0.1 5000 1 &
if make > "$LOG/make.log" 2>&1 && [ -x server ] && [ -x worker ] && [ -x client ]; then
    built=1
else
    built=0
fi
./server "$PORT" > "$LOG/server.log" 2>&1 & SPID=$!
./worker "$HOST" "$PORT" 1 > "$LOG/worker.log" 2>&1 & WPID=$!
if [ $built = 1 ] &&
   wait_line "$LOG/server.log" "server: listening on port $PORT" 2 &&
   wait_line "$LOG/worker.log" "worker: connected to $HOST:$PORT, K=1" 2; then
    ok 1 "three executables; both start lines printed"
else
    bad 1 "build or start lines missing (see $LOG/make.log, server.log, worker.log)"
fi

# ---- 2: submit "echo hello" 10; 2 s later status; fetch
cl $C submit "echo hello" 10; id=$LINE
sleep 2
cl $C status "$id"; s=$LINE
cl $C fetch "$id"; f=$LINE
PFX=${id%-*}
case $id in T*-[0-9]*) ;; *) PFX=T11 ;; esac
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
cl $C submit "exit 3" 10; a=$LINE
cl $C submit "ls /nonexistent" 10; b=$LINE
wait_final "$a" 5; wait_final "$b" 5
cl $C status "$a"; sa=$LINE
cl $C status "$b"; sb=$LINE
$C fetch "$a" > "$LOG/fetch3a" 2> /dev/null
$C fetch "$b" > "$LOG/fetch3b" 2> /dev/null
if [ "$sa" = "$a DONE 3" ] && [ "$sb" = "$b DONE $LS_CODE" ] &&
   grep -q "No such file" "$LOG/fetch3b"; then
    ok 3 "$sa; $sb; output has 'No such file'"
else
    bad 3 "'$sa', '$sb' (want DONE 3, DONE $LS_CODE + 'No such file')"
fi
[ "$OS" != Linux ] && echo "        (non-Linux: ls exits $LS_CODE here, Ubuntu expects 2)"

# ---- 4: submit "sleep 100" 2; 4 s later status; pgrep -xf "sleep 100"
cl $C submit "sleep 100" 2; id=$LINE
sleep 4
cl $C status "$id"; s=$LINE
if [ "$s" = "$id KILLED TIMEOUT" ] && ! pgrep -xf "sleep 100" > /dev/null; then
    ok 4 "$s; pgrep finds nothing"
else
    bad 4 "status '$s', pgrep: $(pgrep -xf 'sleep 100' | tr '\n' ' ')"
fi

# ---- 5: submit "sleep 30" 60; 1 s later status; cancel; status; pgrep
cl $C submit "sleep 30" 60; id=$LINE
sleep 1
cl $C status "$id"; s1=$LINE
cl $C cancel "$id"; c=$LINE
cl $C status "$id"; s2=$LINE
if [ "$s1" = "$id RUNNING" ] && [ "$c" = "$id CANCELLED" ] &&
   [ "$s2" = "$id CANCELLED" ] && ! pgrep -xf "sleep 30" > /dev/null; then
    ok 5 "RUNNING; CANCELLED; CANCELLED; nothing running"
else
    bad 5 "'$s1' / '$c' / '$s2' / pgrep: $(pgrep -xf 'sleep 30' | tr '\n' ' ')"
fi

# ---- 6: K = 1, three "sleep 3" back to back; count every 0.5 s
cl $C submit "sleep 3" 10; i1=$LINE
cl $C submit "sleep 3" 10; i2=$LINE
cl $C submit "sleep 3" 10; i3=$LINE
max=0
all=0
end=$(($(date +%s) + 12))
while [ "$(date +%s)" -le $end ]; do
    n=$(count_exact "sleep 3")
    [ "$n" -gt $max ] && max=$n
    all=1
    for id in $i1 $i2 $i3; do
        cl $C status "$id"
        [ "$LINE" = "$id DONE 0" ] || all=0
    done
    [ $all = 1 ] && break
    sleep 0.5
done
if [ $max -le 1 ] && [ $all = 1 ]; then
    ok 6 "max $max running at once; all three DONE 0 within 12 s"
else
    bad 6 "max running $max, all DONE: $all"
fi

# ---- 7: eight clients in the same second, each submit "sleep 2" 10
rm -f "$LOG"/r7.*
i=1
while [ $i -le 8 ]; do
    ($C submit "sleep 2" 10 > "$LOG/r7.$i" 2> /dev/null &)
    i=$((i + 1))
done
n=0
while [ $n -lt 20 ]; do
    got=$(cat "$LOG"/r7.* 2> /dev/null | grep -c '^T')
    [ "$got" -ge 8 ] && break
    sleep 0.1; n=$((n + 1))
done
ids=$(cat "$LOG"/r7.* 2> /dev/null | grep '^T')
uniq=$(printf '%s\n' "$ids" | sort -u | grep -c '^T')
all=0
if [ "$uniq" -eq 8 ]; then
    end=$(($(date +%s) + 25))
    while [ "$(date +%s)" -le $end ]; do
        all=1
        for id in $ids; do
            cl $C status "$id"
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
mkfifo "$LOG/ncin"
nc "$HOST" "$PORT" <> "$LOG/ncin" > /dev/null 2>&1 & NCPID=$!
sleep 0.5
($C submit "echo x" 10 > "$LOG/r8" 2> /dev/null &)
n=0
while ! grep -q '^T' "$LOG/r8" 2> /dev/null && [ $n -lt 20 ]; do sleep 0.1; n=$((n + 1)); done
if alive "$NCPID" && grep -q '^T' "$LOG/r8"; then
    ok 8 "submit got $(head -n 1 "$LOG/r8") within 2 s while nc said nothing"
else
    bad 8 "no id within 2 s (nc alive: $(alive "$NCPID" && echo yes || echo no))"
fi
kill "$NCPID" 2> /dev/null; wait "$NCPID" 2> /dev/null; NCPID=

# ---- 9: status T12-99999 (our team's prefix)
cl $C status "$PFX-99999"
if [ "$LINE" = "$PFX-99999 UNKNOWN" ] && [ $RC -eq 2 ]; then
    ok 9 "$LINE, exit code 2"
else
    bad 9 "'$LINE', exit code $RC"
fi

# ---- 10: ps -o pid,ppid,stat,comm --ppid <worker pid>
z=$(zombies_of "$WPID")
if alive "$WPID" && [ "$z" -eq 0 ]; then
    ok 10 "no child of the worker in state Z"
else
    bad 10 "$z zombie(s); worker alive: $(alive "$WPID" && echo yes || echo no)"
fi

# ---- 11: open descriptors of server and worker, before and after 100 jobs
sleep 1
fs1=$(fd_count "$SPID"); fw1=$(fd_count "$WPID")
i=0
last=
while [ $i -lt 100 ]; do
    cl $C submit "echo hi" 10; last=$LINE
    i=$((i + 1))
done
wait_final "$last" 60
sleep 1
fs2=$(fd_count "$SPID"); fw2=$(fd_count "$WPID")
if [ -n "$fs1" ] && [ "$fs1" = "$fs2" ] && [ "$fw1" = "$fw2" ] && [ "$fs1" -gt 0 ] && [ "$fw1" -gt 0 ]; then
    ok 11 "server $fs1 -> $fs2, worker $fw1 -> $fw2"
else
    bad 11 "server $fs1 -> $fs2, worker $fw1 -> $fw2"
fi
[ "$OS" != Linux ] && echo "        (non-Linux: lsof -p instead of /proc/<pid>/fd)"

# ---- 12: SIGTERM to the worker mid-job, then to the server, then restart
cl $C submit "sleep 30" 60; id=$LINE
sleep 1
kill -TERM "$WPID"
sleep 2
cl $C status "$id"; s=$LINE
worker_gone=no
alive "$WPID" || worker_gone=yes
z=$(zombies_of "$WPID")
wait "$WPID" 2> /dev/null; WPID=
kill -TERM "$SPID"
server_gone=no
wait_dead "$SPID" 4 && server_gone=yes
wait "$SPID" 2> /dev/null
./server "$PORT" > "$LOG/server12.log" 2>&1 & SPID=$!
restarted=no
wait_line "$LOG/server12.log" "server: listening on port $PORT" 2 &&
    ! grep -q "Address already in use" "$LOG/server12.log" && restarted=yes
if [ "$s" = "$id KILLED SIGNAL 9" ] && ! pgrep -xf "sleep 30" > /dev/null &&
   [ $worker_gone = yes ] && [ "$z" -eq 0 ] && [ $server_gone = yes ] &&
   [ $restarted = yes ]; then
    ok 12 "$s; worker exited, no zombies; server exited, new one listening"
else
    bad 12 "status '$s', worker gone $worker_gone, zombies $z, server gone $server_gone, restart $restarted"
fi

# ---- 13: kill -9 the server mid-job; nothing accepted is lost
stop "$SPID"; SPID=
rm -f jobs.log
./server "$PORT" > "$LOG/server13a.log" 2>&1 & SPID=$!
./worker "$HOST" "$PORT" 1 > "$LOG/worker13a.log" 2>&1 & WPID=$!
wait_line "$LOG/worker13a.log" "worker: connected" 2
cl $C submit "echo a" 10; A=$LINE
sleep 2
cl $C submit "sleep 4" 20; B=$LINE
cl $C submit "echo c" 10; Cid=$LINE
sleep 1
kill -9 "$SPID"
kill -TERM "$WPID" 2> /dev/null
wait_dead "$SPID" 5; wait_dead "$WPID" 5
wait "$SPID" "$WPID" 2> /dev/null
./server "$PORT" > "$LOG/server13b.log" 2>&1 & SPID=$!
wait_line "$LOG/server13b.log" "server: listening on port $PORT" 2
./worker "$HOST" "$PORT" 1 > "$LOG/worker13b.log" 2>&1 & WPID=$!
sleep 12
cl $C status "$A"; sa=$LINE
cl $C status "$B"; sb=$LINE
cl $C status "$Cid"; sc=$LINE
cl $C fetch "$A"; fa=$LINE
cl $C fetch "$Cid"; fc=$LINE
cl $C submit "echo d" 10; D=$LINE
if [ "$sa" = "$A DONE 0" ] && [ "$sb" = "$B DONE 0" ] && [ "$sc" = "$Cid DONE 0" ] &&
   [ "$fa" = a ] && [ "$fc" = c ] && [ -n "$D" ] &&
   [ "$D" != "$A" ] && [ "$D" != "$B" ] && [ "$D" != "$Cid" ]; then
    ok 13 "$sa; $sb; $sc; a; c; D = $D"
else
    bad 13 "'$sa' '$sb' '$sc' fetch '$fa' '$fc' D '$D'"
fi

echo "check: $PASS/13 rows passed (logs in $LOG)"
[ $FAIL -eq 0 ]
