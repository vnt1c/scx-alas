WL_KEYS=(share_ratio share_err_pct)

WEIGHT_EXPECTED=3.057

wl_secs() {
	((SHORT)) && echo 10 || echo 32
}

wl_target() {
	:
}

wl_prepare() {
	:
}

ticks() {
	awk '{ print $14 + $15 }' "/proc/$1/stat"
}

wl_run() {
	local dur cpu hi lo hi0 lo0 hi1 lo1 ratio
	dur=$(($(wl_secs) - 2))
	cpu=$(($(all_cpus | tail -1)))
	[[ $(cat "$CPU_SYS/cpu$cpu/online" 2>/dev/null || echo 1) == 1 ]] || cpu=0
	taskset -c "$cpu" bash -c 'while :; do :; done' >/dev/null 2>&1 &
	hi=$!
	taskset -c "$cpu" bash -c 'while :; do :; done' >/dev/null 2>&1 &
	lo=$!
	renice -n 0 -p "$hi" >/dev/null
	renice -n 5 -p "$lo" >/dev/null
	sleep 2
	hi0=$(ticks "$hi")
	lo0=$(ticks "$lo")
	sleep "$dur"
	hi1=$(ticks "$hi")
	lo1=$(ticks "$lo")
	kill "$hi" "$lo"
	wait "$hi" "$lo" 2>/dev/null
	((lo1 > lo0)) || return 1
	ratio=$(awk -v a=$((hi1 - hi0)) -v b=$((lo1 - lo0)) 'BEGIN { printf "%.3f", a / b }')
	echo "cpu=$cpu nice0_ticks=$((hi1 - hi0)) nice5_ticks=$((lo1 - lo0))" >"$OUT/weight.log"
	metric share_ratio "$ratio"
	metric share_err_pct "$(awk -v r="$ratio" -v e="$WEIGHT_EXPECTED" 'BEGIN { d = (r - e) / e * 100; printf "%.2f", d < 0 ? -d : d }')"
}
