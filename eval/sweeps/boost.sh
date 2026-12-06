#!/usr/bin/env bash
set -u
source "$(dirname "$0")/../../tests/lib.sh"

RUN_SECS=${RUN_SECS:-20}
NR_HOGS=${NR_HOGS:-$(nproc)}
CSV=${CSV:-/tmp/scx_alas_sweep.csv}
QUICK=${QUICK:-0}
PROBE="$ROOT/build/probe"
QUIET=1
if ((QUICK)); then
	WORKLOADS=${WORKLOADS:-probe}
	CONFIGS=(
		"--boost 0"
		"--boost 20000"
		"--boost 1000000"
		"--boost 20000 --no-preempt"
		"eevdf"
	)
else
	WORKLOADS=${WORKLOADS:-"probe heavy"}
	CONFIGS=(
		"--boost 0"
		"--boost 1000"
		"--boost 5000"
		"--boost 20000"
		"--boost 100000"
		"--boost 1000000"
		"--boost 20000 --no-preempt"
		"eevdf"
	)
fi
declare -A WL_ARGS=(
	[probe]="4 2000 100"
	[light]="-m 2 -t 4 -R 400"
	[light-nolock]="-m 2 -t 4 -R 400 -L"
	[heavy]="-m 2 -t 4"
)
declare -A WL_P99

field() {
	if [[ -z $2 ]]; then
		echo "-"
		return
	fi
	grep -o "$1=[0-9.]*" "$2" | tail -1 | cut -d= -f2
}

cpu_times() {
	awk '/^cpu / { t = 0; for (i = 2; i <= NF; i++) t += $i; print $5 + $6, t }' /proc/stat
}

if [[ ! -x $PROBE ]]; then
	echo "$PROBE not found; run make first"
	exit 2
fi
find_schbench
echo "workload,config,wl_p50_us,wl_p99_us,wl_p999_us,wl_rps,sched_p99_us,sched_p999_us,max_wait_us,idle_pct,wakeups,clamped,kicks,kick_wasted,bogo_ops_s" >"$CSV"

for wl in $WORKLOADS; do
	read -ra wl_args <<<"${WL_ARGS[$wl]}"
	for cfg in "${CONFIGS[@]}"; do
		read -ra args <<<"$cfg"
		echo "== $wl ${WL_ARGS[$wl]} + stress-ng x$NR_HOGS, $cfg"
		if [[ $cfg == eevdf ]]; then
			[[ $(cat $SYS/state) == disabled ]] || fail "eevdf run: a sched_ext scheduler is loaded"
			LOG=
		else
			start_scheduler "${args[@]}" "$@"
		fi

		SOUT=$(mktemp /tmp/scx_alas_stress.XXXXXX.log)
		OUT=$(mktemp /tmp/scx_alas_workload.XXXXXX.log)
		read -r idle0 total0 < <(cpu_times)
		stress-ng --cpu "$NR_HOGS" --timeout "${RUN_SECS}s" --metrics-brief >"$SOUT" 2>&1 &
		STRESS_PID=$!
		BG_PIDS+=("$STRESS_PID")
		if [[ $wl == probe ]]; then
			"$PROBE" "${wl_args[@]}" "$RUN_SECS" >"$OUT" 2>&1 ||
				fail "$wl $cfg: probe exited non-zero"
		else
			"$SCHBENCH" "${wl_args[@]}" -r "$RUN_SECS" -i "$RUN_SECS" >"$OUT" 2>&1 ||
				fail "$wl $cfg: schbench exited non-zero"
		fi
		wait "$STRESS_PID" || fail "$wl $cfg: stress-ng exited non-zero"
		read -r idle1 total1 < <(cpu_times)
		if [[ $cfg != eevdf ]]; then
			check_attached "$wl $cfg"
			stop_scheduler
		fi

		idle=$(awk -v a=$((idle1 - idle0)) -v b=$((total1 - total0)) 'BEGIN { printf "%.1f", (b > 0 ? 100 * a / b : 0) }')
		bogo=$(awk '/metrc:.*\] cpu / { print $(NF - 1) }' "$SOUT")
		if [[ $wl == probe ]]; then
			p50=$(field p50_us "$OUT")
			p99=$(field p99_us "$OUT")
			p999=$(field p999_us "$OUT")
			rps=-
		else
			p50=$(schbench_pct "$OUT" 50.0)
			p99=$(schbench_pct "$OUT" 99.0)
			p999=$(schbench_pct "$OUT" 99.9)
			rps=$(awk '/average rps:/ { print $3 }' "$OUT")
		fi
		echo "$wl,$cfg,$p50,$p99,$p999,$rps,$(field p99_us "$LOG"),$(field p999_us "$LOG"),$(field max_wait_us "$LOG"),$idle,$(field wakeups "$LOG"),$(field clamped "$LOG"),$(field kick_preempt "$LOG"),$(field kick_wasted "$LOG"),$bogo" >>"$CSV"
		WL_P99["$wl $cfg"]=$p99
	done
done

echo
FMT="%-12s %-27s %8s %8s %8s %7s %9s %10s %9s %6s %8s %7s %7s %8s\n"
printf "$FMT" load config wl_p50 wl_p99 wl_p999 wl_rps sched_p99 sched_p999 max_wait idle% clamped% kicks wasted% bogo_ops
tail -n +2 "$CSV" | while IFS=, read -r wl cfg w50 w99 w999 rps o99 o999 mw idle wk cl k kw b; do
	clp=$(awk -v a="$cl" -v b="$wk" 'BEGIN { if (b > 0) printf "%.1f", 100 * a / b; else print "-" }')
	kwp=$(awk -v a="$kw" -v b="$k" 'BEGIN { if (b > 0) printf "%.1f", 100 * a / b; else print "-" }')
	printf "$FMT" "$wl" "$cfg" "$w50" "$w99" "$w999" "$rps" "$o99" "$o999" "$mw" "$idle" "$clp" "$k" "$kwp" "$b"
done
echo "csv: $CSV (latencies in us)"
echo

if [[ " $WORKLOADS " == *" probe "* ]]; then
	P_B0=${WL_P99["probe --boost 0"]:-}
	P_BMAX=${WL_P99["probe --boost 1000000"]:-}
	P_PRE=${WL_P99["probe --boost 20000"]:-}
	P_NOPRE=${WL_P99["probe --boost 20000 --no-preempt"]:-}
	if [[ -z $P_B0 || -z $P_BMAX || -z $P_PRE || -z $P_NOPRE ]]; then
		fail "missing probe results"
	else
		awk -v a="$P_B0" -v b="$P_BMAX" 'BEGIN { exit !(a >= 2 * b) }' ||
			fail "probe: p99 at B=0 (${P_B0}us) is not at least 2x p99 at B=1s (${P_BMAX}us)"
		awk -v a="$P_PRE" -v b="$P_NOPRE" 'BEGIN { exit !(a < b) }' ||
			fail "probe: at B=20ms, preemption (${P_PRE}us) did not beat --no-preempt (${P_NOPRE}us)"
	fi
else
	echo "no probe workload, gate not checked"
fi

finish "BOOST SWEEP"
