WL_KEYS=(probe_p50_us probe_p99_us probe_p999_us probe_max_us bogo_ops)
PROBE_ARGS="4 1000 50"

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
	local dur sp pargs
	dur=$(wl_secs)
	stress-ng --cpu "$NCPU" --timeout "$((dur + 2))s" --metrics-brief >"$OUT/stress.log" 2>&1 &
	sp=$!
	sleep 1
	read -ra pargs <<<"$PROBE_ARGS"
	cg_exec "$PROBE" "${pargs[@]}" "$dur" >"$OUT/probe.log" 2>&1 || return 1
	wait "$sp" || return 1
	metric probe_p50_us "$(kv_get p50_us "$OUT/probe.log")"
	metric probe_p99_us "$(kv_get p99_us "$OUT/probe.log")"
	metric probe_p999_us "$(kv_get p999_us "$OUT/probe.log")"
	metric probe_max_us "$(kv_get max_us "$OUT/probe.log")"
	metric bogo_ops "$(stress_bogo "$OUT/stress.log")"
}
