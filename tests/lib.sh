ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
BIN=${BIN:-$ROOT/build/scx_alas}
OPS_NAME=${OPS_NAME:-alas}
SYS=/sys/kernel/sched_ext

LOG=
LOADER_PID=
BG_PIDS=()
FAILED=0

fail() {
	echo "FAIL: $*"
	FAILED=1
}

cleanup() {
	local pid
	for pid in "${BG_PIDS[@]}"; do
		kill "$pid" 2>/dev/null
	done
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
	local ops
	ops=$(cat $SYS/root/ops 2>/dev/null)
	[[ $ops == "$OPS_NAME" || $ops == "${OPS_NAME}_"* ]] ||
		fail "$when: root/ops is '$ops', not '$OPS_NAME'"
	[[ $(cat $SYS/enable_seq) == "$SEQ_ATTACHED" ]] ||
		fail "$when: enable_seq changed (scheduler restarted)"
	kill -0 "$LOADER_PID" 2>/dev/null || fail "$when: loader exited"
}

start_scheduler() {
	if [[ $EUID -ne 0 ]]; then
		echo "must run as root"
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
	LOG=$(mktemp /tmp/scx_alas_test.XXXXXX.log)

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
}

stop_scheduler() {
	local rej_after
	rej_after=$(cat $SYS/nr_rejected)
	[[ $rej_after == "$REJ_BEFORE" ]] ||
		fail "nr_rejected went from $REJ_BEFORE to $rej_after"

	echo "== unloading"
	kill -INT "$LOADER_PID"
	wait "$LOADER_PID"
	LOADER_PID=
	[[ $(cat $SYS/state) == disabled ]] || fail "state not disabled after unload"

	if [[ ${QUIET:-0} != 1 ]]; then
		echo "== loader output without per-interval stats ($LOG)"
		grep -v '^stats: ' "$LOG"
	fi
}

schbench_pct() {
	awk -v pct="$2" '
		/Latencies/ { w = /Wakeup/; next }
		w && index($0, pct "th:") { sub(".*" pct "th: *", ""); v = $1 }
		END { print v }' "$1"
}

find_schbench() {
	local home
	home=$(getent passwd "${SUDO_USER:-$USER}" | cut -d: -f6)
	SCHBENCH=${SCHBENCH:-$home/src/schbench/schbench}
	if [[ ! -x $SCHBENCH ]]; then
		echo "$SCHBENCH not found; set SCHBENCH=/path/to/schbench"
		exit 2
	fi
}

finish() {
	if ((FAILED)); then
		echo "$1 FAILED"
		exit 1
	fi
	echo "$1 PASSED"
}
