#!/usr/bin/env bash
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN="$ROOT/build/scx_alas"
SYS=/sys/kernel/sched_ext
STRESS_SECS=${STRESS_SECS:-30}

LOG=$(mktemp /tmp/scx_alas_smoke.XXXXXX.log)
LOADER_PID=
FAILED=0

fail() {
	echo "FAIL: $*"
	FAILED=1
}

cleanup() {
	if [[ -n $LOADER_PID ]] && kill -0 "$LOADER_PID" 2>/dev/null; then
		kill -INT "$LOADER_PID"
		wait "$LOADER_PID" 2>/dev/null
	fi
}
trap cleanup EXIT

check_attached() {
	local when=$1
	[[ $(cat $SYS/state) == enabled ]] ||
		fail "$when: state is '$(cat $SYS/state)', expected enabled"
	[[ $(cat $SYS/root/ops 2>/dev/null) == alas ]] ||
		fail "$when: root/ops is not 'alas'"
	[[ $(cat $SYS/enable_seq) == "$SEQ_ATTACHED" ]] ||
		fail "$when: enable_seq changed (scheduler restarted)"
	kill -0 "$LOADER_PID" 2>/dev/null || fail "$when: loader exited"
}

if [[ $EUID -ne 0 ]]; then
	echo "must run as root (sudo $0 $*)"
	exit 2
fi
if [[ ! -x $BIN ]]; then
	echo "$BIN not found; run make first"
	exit 2
fi
if [[ $(cat $SYS/state) != disabled ]]; then
	echo "a sched_ext scheduler is already loaded ($(cat $SYS/root/ops 2>/dev/null))"
	exit 2
fi

SEQ_BEFORE=$(cat $SYS/enable_seq)
REJ_BEFORE=$(cat $SYS/nr_rejected)

echo "== loading: $BIN $*"
"$BIN" "$@" >"$LOG" 2>&1 &
LOADER_PID=$!

for _ in $(seq 50); do
	[[ $(cat $SYS/state) == enabled ]] && break
	kill -0 "$LOADER_PID" 2>/dev/null || break
	sleep 0.1
done
if [[ $(cat $SYS/state) != enabled ]]; then
	echo "FAIL: scheduler did not attach"
	cat "$LOG"
	exit 1
fi
SEQ_ATTACHED=$(cat $SYS/enable_seq)
[[ $SEQ_ATTACHED -eq $((SEQ_BEFORE + 1)) ]] ||
	fail "enable_seq jumped from $SEQ_BEFORE to $SEQ_ATTACHED during load"
check_attached "after load"

echo "== hackbench"
hackbench -g 8 -l 2000 >/dev/null || fail "hackbench exited non-zero"
check_attached "after hackbench"

echo "== stress-ng (${STRESS_SECS}s, all CPUs) + hackbench in parallel"
stress-ng --cpu 0 --timeout "${STRESS_SECS}s" --quiet &
STRESS_PID=$!
while kill -0 "$STRESS_PID" 2>/dev/null; do
	hackbench -g 4 -l 500 >/dev/null || fail "hackbench under stress exited non-zero"
	sleep 1
done
wait "$STRESS_PID" || fail "stress-ng exited non-zero"
check_attached "after stress"

REJ_AFTER=$(cat $SYS/nr_rejected)
[[ $REJ_AFTER == "$REJ_BEFORE" ]] ||
	fail "nr_rejected went from $REJ_BEFORE to $REJ_AFTER"

echo "== unloading"
kill -INT "$LOADER_PID"
wait "$LOADER_PID"
LOADER_PID=
[[ $(cat $SYS/state) == disabled ]] || fail "state not disabled after unload"

echo "== loader output ($LOG)"
cat "$LOG"

if ((FAILED)); then
	echo "SMOKE TEST FAILED"
	exit 1
fi
echo "SMOKE TEST PASSED"
