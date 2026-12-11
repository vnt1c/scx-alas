#!/usr/bin/env bash
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$ROOT/build/scx_alas
PROBE=$ROOT/build/probe
SYS=/sys/kernel/sched_ext
CG=/sys/fs/cgroup/alas-demo
TARGET_US=${TARGET_US:-150}
START_B_US=${START_B_US:-1000000}
RUN_SECS=${RUN_SECS:-25}
BASE_SECS=${BASE_SECS:-10}
LOG=$(mktemp /tmp/alas_demo.XXXXXX.log)
CTL=$(mktemp /tmp/alas_demo_ctl.XXXXXX.csv)
LOADER_PID=

bold() { printf '\n\033[1m%s\033[0m\n' "$*"; }
action() { printf '\033[33m(%s)\033[0m\n' "$*"; }
pause() { action "${1:-press Enter to continue}"; read -r; }

cleanup() {
	pkill -f "stress-ng --cpu" 2>/dev/null
	[[ -n $LOADER_PID ]] && kill -INT "$LOADER_PID" 2>/dev/null && wait "$LOADER_PID" 2>/dev/null
	rmdir "$CG" 2>/dev/null
}
trap cleanup EXIT

[[ $EUID -eq 0 ]] || { echo "run with sudo"; exit 2; }
[[ -x $BIN && -x $PROBE ]] || { echo "run make first"; exit 2; }
[[ $(cat $SYS/state) == disabled ]] || { echo "a sched_ext scheduler is already loaded"; exit 2; }
mkdir -p "$CG"

run_probe() {
	stress-ng --cpu "$(nproc)" --timeout "$(($1 + 1))s" --quiet &
	local sp=$!
	bash -c 'echo $$ >"$1/cgroup.procs" && shift && exec "$@"' _ "$CG" "$PROBE" 4 1000 50 "$1"
	wait "$sp"
}

clear
bold "Adaptive-Boost LAS demo  ($(nproc) CPUs, kernel $(uname -r))"
action "show the architecture figure and explain the algorithm, then come back here"
pause

bold "Workload"
echo "  interactive: build/probe, 4 threads, wake every 1 ms, do 50 us of work (in cgroup $CG)"
echo "  batch:       stress-ng --cpu $(nproc), CPU hogs outside the cgroup"
echo "  metric:      wakeup latency (time from waking up to running)"
action "explain the workload: interactive task competing with CPU hogs"
pause

bold "Step 1: default Linux scheduler (EEVDF), no sched_ext scheduler loaded"
echo "sched_ext state: $(cat $SYS/state)"
action "point out state is 'disabled'"
pause "press Enter to run the workload under EEVDF for ${BASE_SECS}s"
run_probe "$BASE_SECS"
action "point out the p99_us number above"
pause

bold "Step 2: load scx_alas with the controller on"
echo "target p99 = ${TARGET_US} us for the probe cgroup; starting B = $((START_B_US / 1000)) ms"
echo "+ $BIN --target-us $TARGET_US --target-cgroup $CG --boost $START_B_US --ctl-log $CTL"
"$BIN" --target-us "$TARGET_US" --target-cgroup "$CG" --boost "$START_B_US" \
	--ctl-log "$CTL" >"$LOG" 2>&1 &
LOADER_PID=$!
for _ in $(seq 50); do
	[[ $(cat $SYS/state) == enabled ]] && break
	sleep 0.1
done
if [[ $(cat $SYS/state) != enabled ]]; then
	echo "scheduler did not attach:"
	cat "$LOG"
	exit 1
fi
grep '^scx_alas: ' "$LOG"
echo "sched_ext state: $(cat $SYS/state)"
echo "active scheduler: $(cat $SYS/root/ops)"
action "point out state is now 'enabled' and the active scheduler is 'alas'"
pause

bold "Step 3: same workload under scx_alas for ${RUN_SECS}s"
echo "live, once per second: target cgroup p99 and the head start B chosen by the controller"
action "narrate: B starts large and the controller lowers it while p99 stays under ${TARGET_US} us"
pause "press Enter to start"
tail -n0 -f "$LOG" | stdbuf -oL grep '^stats:' |
	stdbuf -oL sed -E 's/.*t=([0-9.]+s).*tp99=([0-9.]+us) B=([0-9]+)us.*/  t=\1  probe-cgroup p99=\2  B=\3 us/' &
TAIL_PID=$!
run_probe "$RUN_SECS"
kill "$TAIL_PID" 2>/dev/null
pkill -P $$ tail 2>/dev/null
echo
echo "controller decisions (100 ms ticks): $(awk -F, 'NR>1{c[$6]++} END{for(a in c) printf "%s=%d ", a, c[a]}' "$CTL")"
echo "last controller tick: $(tail -1 "$CTL" | awk -F, '{printf "smoothed p99=%s us, B=%s us", $4, $5}')"
echo "sched_ext state: $(cat $SYS/state), scheduler: $(cat $SYS/root/ops)  (still attached, never ejected)"
action "compare the probe p99 above with the EEVDF run; point out B settled well below where it started"
pause

bold "Step 4: unload the scheduler"
kill -INT "$LOADER_PID"
wait "$LOADER_PID" 2>/dev/null
LOADER_PID=
grep -E '^scx_alas: (target|total|gen_switches|ctl) ' "$LOG"
echo "sched_ext state: $(cat $SYS/state)"
action "point out max_wait_us (starvation bound) and that the system is back on EEVDF"
bold "Done. Full loader log: $LOG   controller log: $CTL"
action "stop the recording"
