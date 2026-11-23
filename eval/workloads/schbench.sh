WL_KEYS=(sch_p50_us sch_p99_us sch_p999_us sch_rps)

wl_secs() {
	((SHORT)) && echo 5 || echo 60
}

wl_target() {
	echo "$CG"
}

wl_prepare() {
	:
}

wl_run() {
	local dur threads
	dur=$(wl_secs)
	threads=$((NCPU / 2 > 0 ? NCPU / 2 : 1))
	cg_exec "$SCHBENCH" -m 2 -t "$threads" -r "$dur" -i "$dur" >"$OUT/schbench.log" 2>&1 || return 1
	metric sch_p50_us "$(schbench_pct "$OUT/schbench.log" 50.0)"
	metric sch_p99_us "$(schbench_pct "$OUT/schbench.log" 99.0)"
	metric sch_p999_us "$(schbench_pct "$OUT/schbench.log" 99.9)"
	metric sch_rps "$(awk '/average rps:/ { print $3 }' "$OUT/schbench.log")"
}
