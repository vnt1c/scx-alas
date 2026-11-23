source "$EVAL/workloads/kbuild.sh"
WL_KEYS=(build_secs sch_p50_us sch_p99_us sch_p999_us sch_rps probe_p50_us probe_p99_us probe_p999_us interactive_secs)

interactive_secs() {
	local t
	t=$(cat "$STATE/kbuild_secs_$(kconfig)" 2>/dev/null)
	awk -v t="${t:-60}" 'BEGIN { d = int(t * 0.8); print (d < 5 ? 5 : d) }'
}

wl_target() {
	echo "$CG"
}

wl_run() {
	local d bp sp pp
	d=$(interactive_secs)
	metric interactive_secs "$d"
	build_once "$(kbuild_out)" "$OUT/build.log" >"$OUT/build_secs" &
	bp=$!
	sleep 2
	cg_exec "$SCHBENCH" -m 2 -t 4 -r "$d" -i "$d" >"$OUT/schbench.log" 2>&1 &
	sp=$!
	cg_exec "$PROBE" 4 1000 50 "$d" >"$OUT/probe.log" 2>&1 &
	pp=$!
	wait "$sp" || return 1
	wait "$pp" || return 1
	wait "$bp" || return 1
	metric build_secs "$(cat "$OUT/build_secs")"
	metric sch_p50_us "$(schbench_pct "$OUT/schbench.log" 50.0)"
	metric sch_p99_us "$(schbench_pct "$OUT/schbench.log" 99.0)"
	metric sch_p999_us "$(schbench_pct "$OUT/schbench.log" 99.9)"
	metric sch_rps "$(awk '/average rps:/ { print $3 }' "$OUT/schbench.log")"
	metric probe_p50_us "$(kv_get p50_us "$OUT/probe.log")"
	metric probe_p99_us "$(kv_get p99_us "$OUT/probe.log")"
	metric probe_p999_us "$(kv_get p999_us "$OUT/probe.log")"
}
