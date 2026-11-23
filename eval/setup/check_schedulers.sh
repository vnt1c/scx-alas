#!/usr/bin/env bash
set -u
source "$(dirname "$0")/../../tests/lib.sh"

QUIET=1
SCHEDS=(
	"alas $ROOT/build/scx_alas"
	"simple $ROOT/build/baselines/scx_simple"
	"flash $ROOT/build/baselines/scx_flash"
)

for entry in "${SCHEDS[@]}"; do
	read -r OPS_NAME BIN <<<"$entry"
	if [[ ! -x $BIN ]]; then
		echo "== $OPS_NAME: $BIN not built, skipping"
		continue
	fi
	before=$FAILED
	FAILED=0
	start_scheduler
	hackbench -g 8 -l 2000 >/dev/null || fail "$OPS_NAME: hackbench exited non-zero"
	stress-ng --cpu 0 --timeout 10s --quiet || fail "$OPS_NAME: stress-ng exited non-zero"
	check_attached "$OPS_NAME"
	stop_scheduler
	((FAILED)) && echo "== $OPS_NAME: FAILED" || echo "== $OPS_NAME: ok"
	((before)) && FAILED=1
done

finish "SCHEDULER CHECK"
