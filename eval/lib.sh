EVAL=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
source "$EVAL/../tests/lib.sh"

CPU_SYS=/sys/devices/system/cpu

user_home() {
	getent passwd "${SUDO_USER:-$USER}" | cut -d: -f6
}

die() {
	echo "FATAL: $*" >&2
	exit 1
}

metric() {
	echo "$1=$2" >>"$OUT/metrics.txt"
}

kv_get() {
	grep -o "$1=[0-9.]*" "$2" 2>/dev/null | tail -1 | cut -d= -f2
}

cg_exec() {
	bash -c 'echo $$ >"$1/cgroup.procs" && shift && exec "$@"' _ "$CG" "$@"
}

cpu_times() {
	awk '/^cpu / { t = 0; for (i = 2; i <= NF; i++) t += $i; print $5 + $6, t }' /proc/stat
}

stress_bogo() {
	awk '/metrc:.*\] cpu / { print $(NF - 1) }' "$1"
}

all_cpus() {
	ls -d "$CPU_SYS"/cpu[0-9]* | sed 's/.*cpu//' | sort -n
}

restore_cpus() {
	local c f
	for c in $(all_cpus); do
		f=$CPU_SYS/cpu$c/online
		[[ -f $f ]] || continue
		if [[ $(cat "$f") != 1 ]]; then
			echo 1 >"$f" || die "could not bring cpu$c back online"
		fi
	done
	[[ -z $(cat "$CPU_SYS/offline") ]] ||
		die "cpus still offline after restore: $(cat "$CPU_SYS/offline")"
}

set_cpu_count() {
	local want=$1 c key kept=0 f
	local -A seen=() keep=()
	local -a order=()

	restore_cpus
	for c in $(all_cpus); do
		key=$(cat "$CPU_SYS/cpu$c/topology/thread_siblings_list")
		if [[ -z ${seen[$key]:-} ]]; then
			seen[$key]=1
			order+=("$key")
		fi
	done
	for key in "${order[@]}"; do
		((kept >= want)) && break
		for c in $(siblings_of "$key"); do
			keep[$c]=1
			kept=$((kept + 1))
		done
	done
	[[ -n ${keep[0]:-} ]] || die "cpu0 is not in the kept set"
	for c in $(all_cpus); do
		[[ -n ${keep[$c]:-} ]] && continue
		f=$CPU_SYS/cpu$c/online
		[[ -f $f ]] || die "cpu$c cannot be taken offline"
		echo 0 >"$f" || die "could not take cpu$c offline"
	done
	[[ $(nproc) -eq $kept ]] ||
		die "asked for $want cpus, kept $kept, but $(nproc) are online"
}

siblings_of() {
	local part a b
	for part in ${1//,/ }; do
		if [[ $part == *-* ]]; then
			a=${part%-*}
			b=${part#*-}
			seq "$a" "$b"
		else
			echo "$part"
		fi
	done
}

bpftrace_start() {
	BT_OUT=$1
	bpftrace "$EVAL/wakelat.bt" >"$BT_OUT" 2>&1 &
	BT_PID=$!
	BG_PIDS+=("$BT_PID")
	for _ in $(seq 300); do
		grep -qE "^Attach(ing|ed) " "$BT_OUT" && return 0
		kill -0 "$BT_PID" 2>/dev/null || break
		sleep 0.1
	done
	cat "$BT_OUT" >&2
	return 1
}

bpftrace_stop() {
	[[ -n ${BT_PID:-} ]] || return 0
	kill -INT "$BT_PID" 2>/dev/null
	wait "$BT_PID" 2>/dev/null
	BT_PID=
}

wakelat_summary() {
	sed -n 's/^@lat_us\[\([0-9]*\)\]: \([0-9]*\)$/\1 \2/p' "$1" | sort -n | awk '
		{ v[NR] = $1; c[NR] = $2; total += $2 }
		END {
			if (!total) exit
			split("0.5 0.99 0.999", qs, " ")
			split("p50 p99 p999", names, " ")
			for (q = 1; q <= 3; q++) {
				cum = 0
				for (i = 1; i <= NR; i++) {
					cum += c[i]
					if (cum >= qs[q] * total) {
						printf "bt_%s_us=%d\n", names[q], v[i]
						break
					}
				}
			}
			printf "bt_max_us=%d\n", v[NR]
			printf "bt_samples=%d\n", total
		}'
}
