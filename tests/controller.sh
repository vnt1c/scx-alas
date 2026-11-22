#!/usr/bin/env bash
set -u
source "$(dirname "$0")/lib.sh"

PROBE="$ROOT/build/probe"
CG=${CG:-/sys/fs/cgroup/alas-target}
TARGET_US=${TARGET_US:-150}
RUN_SECS=${RUN_SECS:-25}
TAIL_SECS=${TAIL_SECS:-5}
MAX_ABOVE_PCT=${MAX_ABOVE_PCT:-15}
PROBE_ARGS=(4 1000 50)
NR_HOGS=${NR_HOGS:-$(nproc)}
BOOST_MAX_US=1000000

if [[ $EUID -ne 0 ]]; then
	echo "must run as root"
	exit 2
fi
if [[ ! -x $PROBE ]]; then
	echo "$PROBE not found; run make first"
	exit 2
fi
mkdir -p "$CG" || exit 2
trap 'cleanup; rmdir "$CG" 2>/dev/null' EXIT

run_case() {
	local name=$1 start_boost=$2
	local ctl_log probe_out stress_pid median above final first

	ctl_log=$(mktemp /tmp/scx_alas_ctl.XXXXXX.csv)
	probe_out=$(mktemp /tmp/scx_alas_probe.XXXXXX.log)
	echo "== $name: target ${TARGET_US}us, start B=${start_boost}us, ${NR_HOGS} hogs outside $CG"
	start_scheduler --target-us "$TARGET_US" --target-cgroup "$CG" \
		--boost "$start_boost" --ctl-log "$ctl_log" "${EXTRA[@]}"

	stress-ng --cpu "$NR_HOGS" --timeout "$((RUN_SECS + 1))s" --quiet &
	stress_pid=$!
	BG_PIDS+=("$stress_pid")
	bash -c 'echo $$ >"$1/cgroup.procs" && shift && exec "$@"' \
		_ "$CG" "$PROBE" "${PROBE_ARGS[@]}" "$RUN_SECS" >"$probe_out" 2>&1 ||
		fail "$name: probe failed: $(cat "$probe_out")"
	wait "$stress_pid"
	check_attached "$name"
	stop_scheduler

	tail_rows() {
		awk -F, -v tail="$TAIL_SECS" '
			NR > 1 { t[NR] = $1; s[NR] = $4; a[NR] = $6; last = NR }
			END {
				for (i = 2; i <= last; i++)
					if (t[i] >= t[last] - tail && a[i] != "wait" && a[i] != "sparse")
						print s[i]
			}' "$ctl_log"
	}
	median=$(tail_rows | sort -n | awk '{ v[NR] = $1 } END { if (NR) print v[int((NR + 1) / 2)] }')
	above=$(tail_rows | awk -v t="$TARGET_US" '{ n++; a += $1 > t } END { if (n) printf "%.1f", 100 * a / n }')
	final=$(tail -1 "$ctl_log" | cut -d, -f5)
	first=$(awk -F, -v t="$TARGET_US" '
		NR > 1 && $6 != "wait" && $6 != "sparse" && $4 <= t { print $1; exit }' "$ctl_log")

	echo "$name: first at or below target at t=${first:-never}s; last ${TAIL_SECS}s: median smoothed p99=${median:-?}us, ${above:-?}% of ticks above target; final B=${final:-?}us"
	grep '^scx_alas: ctl ' "$LOG"
	grep '^scx_alas: target ' "$LOG"
	echo "probe (whole run, includes convergence): $(cat "$probe_out")"
	echo "controller log: $ctl_log"

	if [[ -z $median || -z $above || -z $final ]]; then
		fail "$name: could not parse controller log"
		return
	fi
	awk -v m="$median" -v t="$TARGET_US" 'BEGIN { exit !(m <= t) }' ||
		fail "$name: median smoothed p99 ${median}us above target"
	awk -v a="$above" -v m="$MAX_ABOVE_PCT" 'BEGIN { exit !(a <= m) }' ||
		fail "$name: ${above}% of ticks above target (max ${MAX_ABOVE_PCT}%)"
	((final < BOOST_MAX_US)) ||
		fail "$name: final B stuck at the maximum"
	(($(field_or_zero tsamples) > 0)) || fail "$name: no samples from the target cgroup"
}

field_or_zero() {
	local v
	v=$(grep -o "$1=[0-9]*" "$LOG" | tail -1 | cut -d= -f2)
	echo "${v:-0}"
}

EXTRA=("$@")
run_case rise 0
run_case fall "$BOOST_MAX_US"

finish "CONTROLLER TEST"
