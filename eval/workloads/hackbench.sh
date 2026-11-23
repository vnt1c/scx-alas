WL_KEYS=(hackbench_secs)

wl_secs() {
	((SHORT)) && echo 5 || echo 40
}

wl_target() {
	:
}

wl_prepare() {
	:
}

wl_run() {
	local groups loops
	groups=$((NCPU / 2 > 10 ? NCPU / 2 : 10))
	((SHORT)) && loops=200 || loops=2000
	hackbench -g "$groups" -l "$loops" >"$OUT/hackbench.log" 2>&1 || return 1
	metric hackbench_secs "$(awk '/^Time:/ { print $2 }' "$OUT/hackbench.log")"
}
