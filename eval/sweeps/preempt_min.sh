#!/usr/bin/env bash
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
RUN=$ROOT/eval/run.sh
VALUES=${VALUES:-"0 50 100 250 500 1000"}
REPS=${REPS:-3}
MATRIX=$(mktemp /tmp/scx_alas_pm.XXXXXX.txt)
BASE=$(mktemp /tmp/scx_alas_pm_base.XXXXXX.txt)

printf 'hackbench alas-b1 alas-b20\nprobe alas-b1 alas-b20\n' >"$MATRIX"
printf 'hackbench eevdf\nprobe eevdf\n' >"$BASE"

"$RUN" --short --yes --reps "$REPS" --id pm-eevdf --matrix "$BASE" || exit 1
for g in $VALUES; do
	ALAS_EXTRA="--preempt-min $g" "$RUN" --short --yes --reps "$REPS" --id "pm-$g" --matrix "$MATRIX" || exit 1
done

median() {
	sort -n | awk '{ v[NR] = $1 } END { if (NR) print v[int((NR + 1) / 2)]; else print "-" }'
}

metric_of() {
	cat "$ROOT"/results/"$1"/"$2"/"$3"/rep*/metrics.txt 2>/dev/null | sed -n "s/^$4=//p" | median
}

loader_of() {
	cat "$ROOT"/results/"$1"/"$2"/"$3"/rep*/loader.log 2>/dev/null | grep -o "$4=[0-9]*" | cut -d= -f2 | median
}

echo
printf '%-9s %-9s %12s %13s %14s %12s\n' preempt_min config hackbench_s probe_p99_us hackbench_kicks protected
printf '%-9s %-9s %12s %13s %14s %12s\n' - eevdf "$(metric_of pm-eevdf hackbench eevdf hackbench_secs)" "$(metric_of pm-eevdf probe eevdf probe_p99_us)" - -
for g in $VALUES; do
	for cfg in alas-b1 alas-b20; do
		printf '%-9s %-9s %12s %13s %14s %12s\n' "${g}us" "$cfg" \
			"$(metric_of "pm-$g" hackbench "$cfg" hackbench_secs)" \
			"$(metric_of "pm-$g" probe "$cfg" probe_p99_us)" \
			"$(loader_of "pm-$g" hackbench "$cfg" kick_preempt)" \
			"$(loader_of "pm-$g" hackbench "$cfg" protected)"
	done
done
