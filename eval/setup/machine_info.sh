#!/usr/bin/env bash
set -u

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=${WORK:-$HOME/work}

kv() {
	printf '%s: %s\n' "$1" "$2"
}

imds() {
	local token
	token=$(curl -s -m 2 -X PUT http://169.254.169.254/latest/api/token \
		-H "X-aws-ec2-metadata-token-ttl-seconds: 60" 2>/dev/null) || return
	curl -s -m 2 -H "X-aws-ec2-metadata-token: $token" \
		"http://169.254.169.254/latest/meta-data/$1" 2>/dev/null
}

git_rev() {
	git -C "$1" describe --always --dirty --tags 2>/dev/null || echo "-"
}

kv date "$(date -Is)"
kv hostname "$(hostname)"
kv ec2_instance_type "$(imds instance-type || true)"
kv ec2_az "$(imds placement/availability-zone || true)"
kv kernel "$(uname -r)"
kv os "$(. /etc/os-release && echo "$PRETTY_NAME")"
kv arch "$(uname -m)"
kv cpu_model "$(lscpu | awk -F: '/Model name/ { gsub(/^ +/, "", $2); print $2; exit }')"
kv nproc "$(nproc)"
kv sockets "$(lscpu | awk -F: '/Socket\(s\)/ { gsub(/ /, "", $2); print $2 }')"
kv threads_per_core "$(lscpu | awk -F: '/Thread\(s\) per core/ { gsub(/ /, "", $2); print $2 }')"
kv numa_nodes "$(lscpu | awk -F: '/NUMA node\(s\)/ { gsub(/ /, "", $2); print $2 }')"
kv l3_cache "$(lscpu | awk -F: '/L3 cache/ { gsub(/^ +/, "", $2); print $2 }')"
kv mem_gib "$(free -g | awk '/^Mem:/ { print $2 }')"
kv smt_active "$(cat /sys/devices/system/cpu/smt/active 2>/dev/null || echo -)"
kv governor "$(cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor 2>/dev/null | sort | uniq -c | xargs || echo -)"
kv intel_no_turbo "$(cat /sys/devices/system/cpu/intel_pstate/no_turbo 2>/dev/null || echo -)"
kv cpufreq_boost "$(cat /sys/devices/system/cpu/cpufreq/boost 2>/dev/null || echo -)"
kv cmdline "$(cat /proc/cmdline)"
kv sched_ext_config "$(grep -h '^CONFIG_SCHED_CLASS_EXT' /boot/config-"$(uname -r)" 2>/dev/null || echo -)"
kv sched_ext_state "$(cat /sys/kernel/sched_ext/state 2>/dev/null || echo missing)"
kv clang "$(clang --version 2>/dev/null | head -1)"
kv gcc "$(gcc --version 2>/dev/null | head -1)"
kv bpftool "$(bpftool --version 2>/dev/null | head -1)"
kv bpftrace "$(bpftrace --version 2>/dev/null | head -1)"
kv postgres "$(psql --version 2>/dev/null)"
kv stress_ng "$(stress-ng --version 2>/dev/null)"
kv scx_alas_rev "$(git_rev "$ROOT")"
kv schbench_rev "$(git_rev "$WORK/schbench")"
kv scx_rev "$(git_rev "$WORK/scx")"
kv linux_src "$(ls -d "$WORK"/linux-* 2>/dev/null | xargs -n1 basename 2>/dev/null | xargs)"
