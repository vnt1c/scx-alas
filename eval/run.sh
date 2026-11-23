#!/usr/bin/env bash
set -u
source "$(dirname "$0")/lib.sh"

usage() {
	cat <<'USAGE'
Usage: sudo eval/run.sh [options]

  --short             short mode: ~8 s runs, tinyconfig builds, 1 repeat
  --reps N            repeats per run (default 5, or 1 with --short)
  --id NAME           results go to results/NAME (default: full or short)
  --rate USD          on-demand hourly rate, for the cost estimate
  --matrix FILE       matrix to run (default eval/matrix.txt)
  --only WL[,WL]      run only these workloads
  --configs C[,C]     run only these configs
  --skip-missing      skip configs whose scheduler binary is not built
  --bpftrace          also record the bpftrace wakeup-latency histogram (adds latency)
  --plan              print the runs and the estimate, then exit (no root needed)
  --measured DIR      estimate from the run times recorded in an earlier results dir
  --yes               start without the 10 s countdown
  --shutdown          power off when finished or on failure (after syncing)
USAGE
}

SHORT=0
REPS=
ID=
RATE=
ONLY=
MATRIX=
CONFIGS=
SKIP_MISSING=0
BT=0
PLAN=0
MEASURED=
YES=0
SHUTDOWN=0

while (($#)); do
	case $1 in
	--short) SHORT=1 ;;
	--reps) REPS=$2; shift ;;
	--id) ID=$2; shift ;;
	--rate) RATE=$2; shift ;;
	--matrix) MATRIX=$2; shift ;;
	--only) ONLY=$2; shift ;;
	--configs) CONFIGS=$2; shift ;;
	--skip-missing) SKIP_MISSING=1 ;;
	--bpftrace) BT=1 ;;
	--plan) PLAN=1 ;;
	--measured) MEASURED=$2; shift ;;
	--yes) YES=1 ;;
	--shutdown) SHUTDOWN=1 ;;
	-h | --help) usage; exit 0 ;;
	*) usage >&2; exit 2 ;;
	esac
	shift
done

[[ -n $REPS ]] || REPS=$((SHORT ? 1 : 5))
if [[ -z $ID ]]; then
	((SHORT)) && ID=short || ID=full
fi
export SHORT

USER_HOME=$(user_home)
export WORK=${WORK:-$USER_HOME/work}
export LINUX_SRC=${LINUX_SRC:-$WORK/linux-7.0}
export PROBE=$ROOT/build/probe
if [[ -z ${SCHBENCH:-} ]]; then
	for s in "$WORK/schbench/schbench" "$USER_HOME/src/schbench/schbench"; do
		[[ -x $s ]] && SCHBENCH=$s && break
	done
fi
export SCHBENCH
export EVAL ROOT
export CG=/sys/fs/cgroup/alas-eval
RES=$ROOT/results/$ID
export STATE=$RES/state
OVERHEAD=$((SHORT ? 8 : 12))
COOLDOWN=$((SHORT ? 2 : 5))
NCPU_ALL=$(nproc)

in_list() {
	[[ -z $2 ]] && return 0
	[[ ",$2," == *",$1,"* ]]
}

cpu_points() {
	local spec=$1 p pts=()
	for p in ${spec//,/ }; do
		[[ $p == all ]] && p=$NCPU_ALL
		((p < NCPU_ALL)) && pts+=("$p")
	done
	((${#pts[@]} == 0)) && ((NCPU_ALL >= 2)) && pts+=($((NCPU_ALL / 2)))
	pts+=("$NCPU_ALL")
	printf '%s\n' "${pts[@]}" | sort -nu
}

RUNS=()
while read -r wl rest; do
	[[ -z $wl || $wl == \#* ]] && continue
	in_list "$wl" "$ONLY" || continue
	cpus=
	cfgs=()
	for tok in $rest; do
		if [[ $tok == cpus=* ]]; then
			cpus=${tok#cpus=}
		else
			cfgs+=("$tok")
		fi
	done
	for cfg in "${cfgs[@]}"; do
		in_list "$cfg" "$CONFIGS" || continue
		if [[ -n $cpus ]]; then
			for n in $(cpu_points "$cpus"); do
				RUNS+=("$wl $cfg $n")
			done
		else
			RUNS+=("$wl $cfg -")
		fi
	done
done <"${MATRIX:-$EVAL/matrix.txt}"

load_config() {
	KIND=
	BIN=
	OPS=
	ARGS=()
	TARGET_US=
	[[ -f $EVAL/configs/$1.conf ]] || die "no config $1"
	source "$EVAL/configs/$1.conf"
}

KEPT=()
declare -A WARNED=()
for r in "${RUNS[@]}"; do
	read -r wl cfg n <<<"$r"
	[[ -f $EVAL/workloads/$wl.sh ]] || die "no workload $wl"
	load_config "$cfg"
	if [[ $KIND != none && ! -x $ROOT/$BIN ]]; then
		if ((PLAN && !SKIP_MISSING)); then
			[[ -n ${WARNED[$cfg]:-} ]] || echo "note: $cfg ($BIN) is not built on this machine"
			WARNED[$cfg]=1
		elif ((SKIP_MISSING)); then
			[[ -n ${WARNED[$cfg]:-} ]] || echo "skipping $cfg: $BIN is not built"
			WARNED[$cfg]=1
			continue
		else
			die "$cfg: $BIN is not built (use --skip-missing to skip it)"
		fi
	fi
	KEPT+=("$r")
done
RUNS=("${KEPT[@]}")

run_dir() {
	local wl=$1 cfg=$2 n=$3 rep=$4
	[[ $n == - ]] && echo "$RES/$wl/$cfg/rep$rep" || echo "$RES/$wl/$cfg@${n}cpu/rep$rep"
}

wl_call() {
	local wl=$1
	shift
	(
		trap 'jobs -p | xargs -r kill 2>/dev/null' EXIT
		source "$EVAL/workloads/$wl.sh"
		"$@"
	)
}

measured_secs() {
	[[ -n $MEASURED ]] || return 1
	cat "$MEASURED"/"$1"/*/rep*/meta.txt 2>/dev/null | sed -n 's/^wall_secs=//p' | sort -n |
		awk '{ v[NR] = $1 } END { if (!NR) exit 1; printf "%d\n", v[int((NR + 1) / 2)] + 0.5 }'
}

declare -A WL_EST=()
declare -A WL_SRC=()
pending=0
secs=0
for ((rep = 1; rep <= REPS; rep++)); do
	for r in "${RUNS[@]}"; do
		read -r wl cfg n <<<"$r"
		[[ -f $(run_dir "$wl" "$cfg" "$n" "$rep")/DONE ]] && continue
		pending=$((pending + 1))
		if [[ -z ${WL_EST[$wl]:-} ]]; then
			if m=$(measured_secs "$wl"); then
				WL_EST[$wl]=$m
				WL_SRC[$wl]=measured
			else
				WL_EST[$wl]=$(($(wl_call "$wl" wl_secs) + OVERHEAD))
				WL_SRC[$wl]=guess
			fi
		fi
		secs=$((secs + WL_EST[$wl] + COOLDOWN))
	done
done
hours=$(awk -v s="$secs" 'BEGIN { printf "%.2f", s / 3600 }')

echo "results: $RES"
echo "mode: $( ((SHORT)) && echo short || echo full ), reps: $REPS, cpus: $NCPU_ALL, bpftrace: $( ((BT)) && echo on || echo off )"
echo "runs: ${#RUNS[@]} per repeat, $pending still to do"
printf '%-12s %s\n' workload configs
for wl in $(printf '%s\n' "${RUNS[@]}" | awk '{ print $1 }' | awk '!seen[$0]++'); do
	printf '%-12s %s\n' "$wl" "$(printf '%s\n' "${RUNS[@]}" | awk -v w="$wl" '$1 == w { print ($3 == "-" ? $2 : $2 "@" $3 "cpu") }' | xargs)"
done
for wl in "${!WL_EST[@]}"; do
	printf '  %-12s %4d s per run (%s)\n' "$wl" "${WL_EST[$wl]}" "${WL_SRC[$wl]}"
done | sort
echo "estimated time: ${hours} h (excludes one-time preparation)"
[[ -n $RATE ]] && echo "estimated cost: \$$(awk -v h="$hours" -v r="$RATE" 'BEGIN { printf "%.2f", h * r }') at \$$RATE/h"
((PLAN)) && exit 0

[[ $EUID -eq 0 ]] || die "must run as root"
[[ -x $PROBE ]] || die "$PROBE not built; run make"
[[ -n $SCHBENCH && -x $SCHBENCH ]] || die "schbench not found; set SCHBENCH"
((!BT)) || command -v bpftrace >/dev/null || die "bpftrace not installed"
[[ $(cat "$SYS/state") == disabled ]] || die "a sched_ext scheduler is already loaded"

CURRENT_LOG=
on_exit() {
	local rc=$?
	if ((rc != 0)) && [[ -n $CURRENT_LOG && -f $CURRENT_LOG ]]; then
		echo "--- last lines of $CURRENT_LOG"
		tail -20 "$CURRENT_LOG"
	fi
	bpftrace_stop
	cleanup
	restore_cpus
	rmdir "$CG" 2>/dev/null
	sysctl -q -w kernel.bpf_stats_enabled=0
	if [[ -n ${SUDO_USER:-} ]]; then
		chown -R "$SUDO_USER": "$ROOT/results" 2>/dev/null
		chown -R "$SUDO_USER": "$WORK"/kbuild-* 2>/dev/null
	fi
	sync
	if ((SHUTDOWN)); then
		echo "run.sh: shutting down (exit status $rc)"
		shutdown -h now
	fi
}
trap on_exit EXIT

if ((!YES)); then
	echo "starting in 10 s (Ctrl-C to abort)"
	sleep 10
fi

mkdir -p "$STATE" "$CG"
[[ -f $RES/machine_info.txt ]] || WORK=$WORK "$EVAL/setup/machine_info.sh" >"$RES/machine_info.txt"
sysctl -q -w kernel.bpf_stats_enabled=1

for wl in $(printf '%s\n' "${RUNS[@]}" | awk '{ print $1 }' | sort -u); do
	tp=$(date +%s)
	NCPU=$NCPU_ALL wl_call "$wl" wl_prepare || die "$wl: preparation failed"
	echo "prepare $wl: $(($(date +%s) - tp)) s" | tee -a "$RES/prepare_times.txt"
done

validate() {
	local k v keys
	keys=$(source "$EVAL/workloads/$1.sh" && echo "${WL_KEYS[@]}")
	for k in $keys; do
		v=$(grep "^$k=" "$OUT/metrics.txt" 2>/dev/null | tail -1 | cut -d= -f2)
		[[ $v =~ ^[0-9]+(\.[0-9]+)?$ ]] || { echo "metric $k missing or not a number: '$v'"; return 1; }
	done
	if ((BT)); then
		v=$(kv_get bt_samples "$OUT/metrics.txt")
		[[ -n $v ]] && ((v > 0)) || { echo "bpftrace recorded no wakeups"; return 1; }
	fi
	if [[ $KIND == alas ]]; then
		grep -q '^scx_alas: total samples=' "$OUT/loader.log" || { echo "loader log has no totals"; return 1; }
		if [[ -n $TARGET_US ]]; then
			(($(wc -l <"$OUT/ctl.csv") > 1)) || { echo "controller log is empty"; return 1; }
		fi
	fi
	((FAILED == 0)) || { echo "scheduler checks failed"; return 1; }
}

run_one() {
	local wl=$1 cfg=$2 n=$3 rep=$4 target t0 t1 rc idle0 total0 idle1 total1 args=() extra=()
	OUT=$(run_dir "$wl" "$cfg" "$n" "$rep")
	export OUT
	load_config "$cfg"
	FAILED=0
	if [[ $n != - ]]; then
		set_cpu_count "$n"
	fi
	export NCPU
	NCPU=$(nproc)
	target=$(wl_call "$wl" wl_target)

	case $KIND in
	none)
		[[ $(cat "$SYS/state") == disabled ]] || { echo "sched_ext is not disabled"; return 1; }
		;;
	alas | scx)
		args=("${ARGS[@]}")
		if [[ $KIND == alas ]]; then
			args+=(--stats-interval 1000 --csv "$OUT/sched.csv")
			[[ -n ${ALAS_EXTRA:-} ]] && read -ra extra <<<"$ALAS_EXTRA" && args+=("${extra[@]}")
			[[ -n $target ]] && args+=(--target-cgroup "$target")
			[[ -n $TARGET_US ]] && args+=(--target-us "$TARGET_US" --ctl-log "$OUT/ctl.csv")
		fi
		BIN=$ROOT/$BIN
		OPS_NAME=$OPS
		start_scheduler "${args[@]}"
		((FAILED == 0)) || return 1
		python3 "$EVAL/bpfstats.py" snapshot "$OUT/bpf_before.json" || return 1
		;;
	esac

	if ((BT)); then
		bpftrace_start "$OUT/wakelat.txt" || { echo "bpftrace failed to start"; return 1; }
	fi

	{
		echo "workload=$wl"
		echo "config=$cfg"
		echo "rep=$rep"
		echo "short=$SHORT"
		echo "ncpu=$NCPU"
		echo "online_cpus=$(cat "$CPU_SYS/online")"
		echo "target=${target:-}"
		echo "sched_args=${args[*]:-}"
		echo "bpftrace=$BT"
	} >"$OUT/meta.txt"

	read -r idle0 total0 < <(cpu_times)
	t0=$(date +%s.%N)
	wl_call "$wl" wl_run
	rc=$?
	t1=$(date +%s.%N)
	read -r idle1 total1 < <(cpu_times)
	metric idle_pct "$(awk -v a=$((idle1 - idle0)) -v b=$((total1 - total0)) 'BEGIN { printf "%.1f", (b > 0 ? 100 * a / b : 0) }')"
	echo "start=$t0" >>"$OUT/meta.txt"
	echo "end=$t1" >>"$OUT/meta.txt"

	bpftrace_stop
	((BT)) && wakelat_summary "$OUT/wakelat.txt" >>"$OUT/metrics.txt"

	if [[ $KIND != none ]]; then
		python3 "$EVAL/bpfstats.py" snapshot "$OUT/bpf_after.json" &&
			python3 "$EVAL/bpfstats.py" delta "$OUT/bpf_before.json" "$OUT/bpf_after.json" \
				"$OUT/bpfstats.txt" >>"$OUT/metrics.txt"
		check_attached "$cfg"
		QUIET=1 stop_scheduler
		cp "$LOG" "$OUT/loader.log"
	fi
	[[ $n != - ]] && restore_cpus

	((rc == 0)) || { echo "workload exited with status $rc"; return 1; }
	validate "$wl"
}

done_runs=0
start_all=$(date +%s)
for ((rep = 1; rep <= REPS; rep++)); do
	for r in "${RUNS[@]}"; do
		read -r wl cfg n <<<"$r"
		dir=$(run_dir "$wl" "$cfg" "$n" "$rep")
		[[ -f $dir/DONE ]] && continue
		done_runs=$((done_runs + 1))
		label="$wl $cfg$([[ $n != - ]] && echo "@${n}cpu") rep$rep"
		printf '[%d/%d] %s ... ' "$done_runs" "$pending" "$label"
		t=$(date +%s)
		tw=$(date +%s.%N)
		rm -rf "$dir"
		mkdir -p "$dir"
		CURRENT_LOG=$dir/run.log
		if ! run_one "$wl" "$cfg" "$n" "$rep" >"$CURRENT_LOG" 2>&1; then
			echo "FAILED"
			touch "$dir/FAILED"
			die "stopping: $label failed (log: $CURRENT_LOG)"
		fi
		CURRENT_LOG=
		echo "wall_secs=$(awk -v a="$tw" -v b="$(date +%s.%N)" 'BEGIN { printf "%.1f", b - a }')" >>"$dir/meta.txt"
		touch "$dir/DONE"
		elapsed=$(($(date +%s) - start_all))
		echo "ok ($(($(date +%s) - t)) s, elapsed $((elapsed / 60)) min)"
		sleep "$COOLDOWN"
	done
done

echo "run.sh: all $pending runs done; results in $RES"
