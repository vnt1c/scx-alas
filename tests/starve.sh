#!/usr/bin/env bash
set -u
source "$(dirname "$0")/lib.sh"

WAKER="$ROOT/build/waker"
NR_WAKERS=${NR_WAKERS:-8}
DELAY_MS=6000
RUN_SECS=10
WAKER_PIDS=()

if [[ ! -x $WAKER ]]; then
	echo "$WAKER not found; run make first"
	exit 2
fi

start_scheduler --boost 10000000 "$@"

for _ in $(seq "$NR_WAKERS"); do
	taskset -c 0 "$WAKER" "$DELAY_MS" 900 100 "$RUN_SECS" &
	WAKER_PIDS+=("$!")
	BG_PIDS+=("$!")
done
taskset -c 0 bash -c 'while :; do :; done' >/dev/null 2>&1 &
HOG=$!
BG_PIDS+=("$HOG")

echo "== hog alone on CPU 0 for $((DELAY_MS / 1000))s, then $NR_WAKERS wakers for ${RUN_SECS}s"
wait "${WAKER_PIDS[@]}"
check_attached "after wakers"
kill "$HOG"
wait "$HOG" 2>/dev/null

stop_scheduler

TMAX_US=$(grep -o 'tmax=[0-9]*' "$LOG" | head -1 | cut -d= -f2)
SLICE_US=$(grep -o 'slice=[0-9]*' "$LOG" | head -1 | cut -d= -f2)
NR_URGENT=$(grep -o 'nr_urgent=[0-9]*' "$LOG" | tail -1 | cut -d= -f2)
MAX_WAIT_US=$(grep -o 'max_wait_us=[0-9]*' "$LOG" | tail -1 | cut -d= -f2)

if [[ -z $TMAX_US || -z $SLICE_US || -z $NR_URGENT || -z $MAX_WAIT_US ]]; then
	fail "could not parse loader output"
else
	LIMIT_US=$((TMAX_US * 3 / 2 + 2 * SLICE_US))
	echo "nr_urgent=$NR_URGENT max_wait=${MAX_WAIT_US}us limit=${LIMIT_US}us"
	((NR_URGENT > 0)) || fail "no tasks were moved to URGENT"
	((MAX_WAIT_US <= LIMIT_US)) || fail "max wait ${MAX_WAIT_US}us over ${LIMIT_US}us"
fi

finish "STARVE TEST"
