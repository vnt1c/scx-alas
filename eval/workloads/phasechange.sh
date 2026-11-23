source "$EVAL/workloads/kbuild.sh"
PHASES=(idle hogs build idle2)
WL_KEYS=(pc_idle_p99_us pc_hogs_p99_us pc_build_p99_us pc_idle2_p99_us pc_idle_p50_us pc_hogs_p50_us pc_build_p50_us pc_idle2_p50_us)

phase_secs() {
	((SHORT)) && echo 4 || echo 30
}

wl_secs() {
	echo $(($(phase_secs) * ${#PHASES[@]} + 5))
}

wl_target() {
	echo "$CG"
}

wl_prepare() {
	:
}

load_start() {
	case $1 in
	hogs)
		setsid stress-ng --cpu "$NCPU" --timeout 3600s --quiet >/dev/null 2>&1 &
		;;
	build)
		setsid bash -c 'rm -rf "$1" && make -s -C "$2" O="$1" "$3" && make -s -C "$2" O="$1" -j"$4"' \
			_ "$WORK/kbuild-phase" "$LINUX_SRC" "$(kconfig)" "$NCPU" >/dev/null 2>&1 &
		;;
	*)
		LOAD_PID=
		return
		;;
	esac
	LOAD_PID=$!
}

load_stop() {
	[[ -n ${LOAD_PID:-} ]] || return 0
	kill -- -"$LOAD_PID" 2>/dev/null
	wait "$LOAD_PID" 2>/dev/null
	LOAD_PID=
}

wl_run() {
	local p dur
	dur=$(phase_secs)
	: >"$OUT/phases.txt"
	for p in "${PHASES[@]}"; do
		load_start "$p"
		echo "$p $(date +%s.%N)" >>"$OUT/phases.txt"
		cg_exec "$PROBE" 4 1000 50 "$dur" >"$OUT/probe_$p.log" 2>&1 || { load_stop; return 1; }
		load_stop
		metric "pc_${p}_p50_us" "$(kv_get p50_us "$OUT/probe_$p.log")"
		metric "pc_${p}_p99_us" "$(kv_get p99_us "$OUT/probe_$p.log")"
	done
	echo "end $(date +%s.%N)" >>"$OUT/phases.txt"
}
