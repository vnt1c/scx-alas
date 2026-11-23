WL_KEYS=(build_secs)

kconfig() {
	((SHORT)) && echo tinyconfig || echo defconfig
}

kbuild_out() {
	echo "$WORK/kbuild-$(kconfig)"
}

build_once() {
	local out=$1 log=$2 t0 t1
	rm -rf "$out"
	make -s -C "$LINUX_SRC" O="$out" "$(kconfig)" >"$log" 2>&1 || return 1
	t0=$(date +%s.%N)
	make -s -C "$LINUX_SRC" O="$out" -j"$NCPU" >>"$log" 2>&1 || return 1
	t1=$(date +%s.%N)
	awk -v a="$t0" -v b="$t1" 'BEGIN { printf "%.2f\n", b - a }'
}

wl_secs() {
	local t
	t=$(cat "$STATE/kbuild_secs_$(kconfig)" 2>/dev/null)
	[[ -n $t ]] && awk -v t="$t" 'BEGIN { printf "%d\n", t + 10 }' || { ((SHORT)) && echo 60 || echo 150; }
}

wl_target() {
	:
}

wl_prepare() {
	local t
	[[ -f $STATE/kbuild_secs_$(kconfig) ]] && return 0
	echo "kbuild: warm-up $(kconfig) build to fill the page cache and time it"
	t=$(build_once "$(kbuild_out)" "$STATE/kbuild_warmup.log") || return 1
	echo "$t" >"$STATE/kbuild_secs_$(kconfig)"
	echo "kbuild: warm-up build took ${t}s"
}

wl_run() {
	local t
	t=$(build_once "$(kbuild_out)" "$OUT/build.log") || return 1
	metric build_secs "$t"
}
