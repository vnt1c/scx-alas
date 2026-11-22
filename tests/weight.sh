#!/usr/bin/env bash
set -u
source "$(dirname "$0")/lib.sh"

SECS=${SECS:-20}
NICE_HI=0
NICE_LO=5
EXPECTED=3.06
TOLERANCE=0.10

cpu_ticks() {
	awk '{ print $14 + $15 }' "/proc/$1/stat"
}

start_hog() {
	taskset -c 0 bash -c 'while :; do :; done' >/dev/null 2>&1 &
	HOG_PID=$!
	BG_PIDS+=("$HOG_PID")
	renice -n "$1" -p "$HOG_PID" >/dev/null
}

start_scheduler "$@"

start_hog $NICE_HI
HI=$HOG_PID
start_hog $NICE_LO
LO=$HOG_PID
sleep 2

HI0=$(cpu_ticks "$HI")
LO0=$(cpu_ticks "$LO")
echo "== two hogs on CPU 0, nice $NICE_HI vs nice $NICE_LO, ${SECS}s"
sleep "$SECS"
HI1=$(cpu_ticks "$HI")
LO1=$(cpu_ticks "$LO")
check_attached "after hogs"

kill "$HI" "$LO"
wait "$HI" "$LO" 2>/dev/null

DHI=$((HI1 - HI0))
DLO=$((LO1 - LO0))
echo "nice $NICE_HI: $DHI ticks, nice $NICE_LO: $DLO ticks"
if ((DLO == 0)); then
	fail "nice $NICE_LO hog got no CPU time"
else
	RATIO=$(awk -v a="$DHI" -v b="$DLO" 'BEGIN { printf "%.2f", a / b }')
	echo "ratio $RATIO, expected $EXPECTED +/- $(awk -v t="$TOLERANCE" 'BEGIN { print t * 100 }')%"
	awk -v r="$RATIO" -v e="$EXPECTED" -v t="$TOLERANCE" \
		'BEGIN { exit !(r >= e * (1 - t) && r <= e * (1 + t)) }' ||
		fail "ratio $RATIO outside tolerance"
fi

stop_scheduler
finish "WEIGHT TEST"
