#!/bin/sh
# recovery_test.sh - Track E. The graded scenario: crash mid-run, restart,
# and assert the job table matches the journal.
# TODO(Track E):
#   1. start the daemon with a fresh journal
#   2. submit a few jobs (some still running)
#   3. kill -9 the daemon
#   4. restart it; it replays the journal
#   5. assert the recovered state is consistent
echo "TODO: implement crash-recovery test"
