#!/usr/bin/env bash
set -u
source "$(dirname "$0")/lib.sh"

STRESS_SECS=${STRESS_SECS:-30}

start_scheduler "$@"

echo "== hackbench"
hackbench -g 8 -l 2000 >/dev/null || fail "hackbench exited non-zero"
check_attached "after hackbench"

echo "== stress-ng (${STRESS_SECS}s, all CPUs) + hackbench in parallel"
stress-ng --cpu 0 --timeout "${STRESS_SECS}s" --quiet &
STRESS_PID=$!
BG_PIDS+=("$STRESS_PID")
while kill -0 "$STRESS_PID" 2>/dev/null; do
	hackbench -g 4 -l 500 >/dev/null || fail "hackbench under stress exited non-zero"
	sleep 1
done
wait "$STRESS_PID" || fail "stress-ng exited non-zero"
check_attached "after stress"

stop_scheduler
finish "SMOKE TEST"
