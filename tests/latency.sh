#!/usr/bin/env bash
set -u
source "$(dirname "$0")/lib.sh"

USER_HOME=$(getent passwd "${SUDO_USER:-$USER}" | cut -d: -f6)
SCHBENCH=${SCHBENCH:-$USER_HOME/src/schbench/schbench}
RUN_SECS=${RUN_SECS:-30}

if [[ ! -x $SCHBENCH ]]; then
	echo "$SCHBENCH not found; set SCHBENCH=/path/to/schbench"
	exit 2
fi

start_scheduler "$@"

OUT=$(mktemp /tmp/scx_alas_schbench.XXXXXX.log)
echo "== schbench -m 2 -t 2 for ${RUN_SECS}s ($OUT)"
"$SCHBENCH" -m 2 -t 2 -r "$RUN_SECS" -i "$RUN_SECS" >"$OUT" 2>&1 ||
	fail "schbench exited non-zero"
check_attached "after schbench"

stop_scheduler

schbench_pct() {
	awk -v pct="$1" '
		/Wakeup Latencies/ { w = 1; next }
		w && index($0, pct "th:") { sub(".*" pct "th: *", ""); v = $1 }
		w && /99\.9th:/ { w = 0 }
		END { print v }' "$OUT"
}

SCH_P50=$(schbench_pct 50.0)
SCH_P99=$(schbench_pct 99.0)
SAMPLES=$(grep -o 'total samples=[0-9]*' "$LOG" | tail -1 | cut -d= -f2)
OUR_P50=$(grep -o 'p50_us=[0-9.]*' "$LOG" | tail -1 | cut -d= -f2)
OUR_P99=$(grep -o 'p99_us=[0-9.]*' "$LOG" | tail -1 | cut -d= -f2)

if [[ -z $SCH_P99 || -z $SAMPLES || -z $OUR_P99 ]]; then
	fail "could not parse schbench or loader output"
else
	echo "schbench:  p50=${SCH_P50}us p99=${SCH_P99}us"
	echo "scheduler: p50=${OUR_P50}us p99=${OUR_P99}us samples=$SAMPLES"
	((SAMPLES > 0)) || fail "scheduler recorded no wakeups"
	RATIO=$(awk -v a="$OUR_P99" -v b="$SCH_P99" 'BEGIN { printf "%.2f", a / b }')
	echo "p99 ratio scheduler/schbench: $RATIO (expected >= 0.5)"
	awk -v r="$RATIO" 'BEGIN { exit !(r >= 0.5) }' ||
		fail "p99 ratio $RATIO below 0.5"
fi

finish "LATENCY TEST"
