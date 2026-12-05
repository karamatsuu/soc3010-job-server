#!/bin/sh
# recovery_crash_test.sh - Track D. kill -9 a journal writer mid-run, restart
# it, and check that the job table it rebuilds matches the journal.
#
# "Matches the journal" is checked against tests/journal_model.awk, which reads
# the journal on its own (no shared code with src/recovery.c).
#
# Usage: tests/recovery_crash_test.sh [path/to/recovery-check] [rounds]
set -eu

BIN=${1:-./recovery-check}
ROUNDS=${2:-25}
HERE=$(dirname "$0")
MODEL="$HERE/journal_model.awk"
DIR=$(mktemp -d "${TMPDIR:-/tmp}/recovery-crash.XXXXXX")
J="$DIR/jobs.log"
trap 'rm -rf "$DIR"' EXIT INT TERM

fail() { echo "FAIL: $*"; exit 1; }

# The table the journal describes, per the model.
expected() { awk -f "$MODEL" "$J" | LC_ALL=C sort; }

# Same table, rebuilt by recovery.c from the journal alone.
replayed() { "$BIN" dump "$J" 2>/dev/null | LC_ALL=C sort; }

compare() {   # compare <what> <file-with-table>
    expected > "$DIR/expect"
    if ! cmp -s "$DIR/expect" "$2"; then
        diff "$DIR/expect" "$2" | head -20
        fail "$1: job table does not match the journal"
    fi
}

echo "recovery crash test ($ROUNDS rounds of kill -9):"

# 1. A clean run: the live table at the end equals the journal.
"$BIN" run "$J" 300 1 2>/dev/null | LC_ALL=C sort > "$DIR/live"
compare "clean run (live table)" "$DIR/live"
replayed > "$DIR/replay"
compare "clean run (replay)" "$DIR/replay"
echo "  ok: clean run, live table == journal == replay"

# 2. kill -9 mid-run, restart, compare. Every few rounds also leave a torn
#    last line, as if the server died inside write().
i=1
while [ "$i" -le "$ROUNDS" ]; do
    "$BIN" run "$J" -1 "$((i + 100))" >/dev/null 2>&1 &
    pid=$!
    sleep "0.$(( (i * 37) % 9 + 1 ))"
    kill -9 "$pid" 2>/dev/null || fail "round $i: writer exited early"
    wait "$pid" 2>/dev/null || true

    if [ $((i % 4)) -eq 0 ]; then
        printf 'START T999999-0 4' >> "$J"
    fi

    # Restart: replay + reopen (cuts torn tail, closes out RUNNING jobs),
    # then stop at once and print the recovered table.
    "$BIN" run "$J" 0 0 2>/dev/null | LC_ALL=C sort > "$DIR/live"
    [ "$(tail -c 1 "$J" | od -An -c | tr -d ' ')" = '\n' ] ||
        fail "round $i: torn last line was not cut off"
    compare "round $i (restarted table)" "$DIR/live"
    if grep -q '|RUNNING|' "$DIR/live"; then
        fail "round $i: a job is still RUNNING after restart"
    fi
    i=$((i + 1))
done

lines=$(wc -l < "$J")
jobs=$(wc -l < "$DIR/live")
lost=$(grep -c '^EXIT [^ ]* -1 ' "$J" || true)
echo "  ok: $ROUNDS crashes, restarted table == journal every time"
echo "      ($lines records, $jobs jobs, $lost jobs closed out as lost)"
echo "ALL PASSED"
