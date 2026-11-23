#!/usr/bin/env bash
set -u

EVAL=$(cd "$(dirname "$0")" && pwd)
REPS=${REPS:-3}
CONFIG=${CONFIG:-alas-b20}

"$EVAL/run.sh" --yes --id bt-on --bpftrace --only probe --configs "$CONFIG" --reps "$REPS" || exit 1
"$EVAL/run.sh" --yes --id bt-off --only probe --configs "$CONFIG" --reps "$REPS" || exit 1

for id in bt-on bt-off; do
	vals=$(cat "$EVAL"/../results/$id/probe/"$CONFIG"/rep*/metrics.txt | sed -n 's/^probe_p99_us=//p' | sort -n | xargs)
	med=$(echo "$vals" | tr ' ' '\n' | awk '{ v[NR] = $1 } END { print v[int((NR + 1) / 2)] }')
	echo "$id: probe p99 per run: $vals  median: $med"
	eval "MED_${id//-/_}=$med"
done
awk -v on="$MED_bt_on" -v off="$MED_bt_off" 'BEGIN { printf "bpftrace on/off ratio of median probe p99: %.2f\n", on / off }'
