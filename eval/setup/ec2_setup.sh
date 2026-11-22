#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=${WORK:-$HOME/work}
LINUX_VER=${LINUX_VER:-7.0}
LINUX_MAJOR=${LINUX_VER%%.*}
LINUX_SRC=$WORK/linux-$LINUX_VER
SCX_REF=${SCX_REF:-}
SKIP_FLASH=${SKIP_FLASH:-0}

step() {
	echo
	echo "=== $*"
}

die() {
	echo "ec2_setup: $*" >&2
	exit 1
}

step "checking the kernel"
[[ -d /sys/kernel/sched_ext ]] ||
	die "/sys/kernel/sched_ext missing: this kernel has no sched_ext (see EC2_GUIDE.md, 'Kernel with sched_ext')"
grep -q '^CONFIG_SCHED_CLASS_EXT=y' "/boot/config-$(uname -r)" ||
	die "CONFIG_SCHED_CLASS_EXT is not y in /boot/config-$(uname -r)"
[[ -r /sys/kernel/btf/vmlinux ]] || die "/sys/kernel/btf/vmlinux missing"
echo "kernel $(uname -r) has sched_ext"

step "installing packages"
sudo apt-get update -q
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -q \
	build-essential clang llvm lld pkg-config git curl xz-utils tmux rsync \
	libbpf-dev libelf-dev zlib1g-dev libzstd-dev libseccomp-dev libssl-dev \
	flex bison bc cpio dwarves autoconf autopoint gawk protobuf-compiler \
	"linux-tools-$(uname -r)" linux-tools-common bpftrace \
	stress-ng rt-tests postgresql postgresql-contrib \
	python3 python3-matplotlib
command -v bpftool >/dev/null || sudo apt-get install -y -q bpftool ||
	die "bpftool not found"

mkdir -p "$WORK"

step "schbench"
if [[ ! -x $WORK/schbench/schbench ]]; then
	[[ -d $WORK/schbench ]] ||
		git clone -q https://git.kernel.org/pub/scm/linux/kernel/git/mason/schbench.git "$WORK/schbench"
	make -C "$WORK/schbench" -j"$(nproc)"
fi
echo "schbench $(git -C "$WORK/schbench" describe --always --tags)"

step "linux-$LINUX_VER source (kernel build workload and scx_simple)"
if [[ ! -f $LINUX_SRC/Makefile ]]; then
	cd "$WORK"
	base=https://cdn.kernel.org/pub/linux/kernel/v$LINUX_MAJOR.x
	curl -fsSLO "$base/linux-$LINUX_VER.tar.xz"
	curl -fsSLO "$base/sha256sums.asc"
	grep " linux-$LINUX_VER.tar.xz\$" sha256sums.asc | sha256sum -c -
	tar -xf "linux-$LINUX_VER.tar.xz"
	cd "$ROOT"
fi
echo "linux source at $LINUX_SRC"

step "building scx_alas and scx_simple"
make -C "$ROOT" vmlinux
make -C "$ROOT" -j"$(nproc)"
make -C "$ROOT" baselines LINUX_SRC="$LINUX_SRC"
make -C "$ROOT" test

step "scx_flash"
if ((SKIP_FLASH)); then
	echo "skipped (SKIP_FLASH=1)"
elif [[ ! -x $ROOT/build/baselines/scx_flash ]]; then
	if ! command -v cargo >/dev/null; then
		curl -fsSL https://sh.rustup.rs | sh -s -- -y --profile minimal
	fi
	source "$HOME/.cargo/env"
	[[ -d $WORK/scx ]] || git clone -q https://github.com/sched-ext/scx "$WORK/scx"
	git -C "$WORK/scx" fetch -q --tags
	ref=${SCX_REF:-$(git -C "$WORK/scx" tag -l 'v*' --sort=-v:refname | head -1)}
	git -C "$WORK/scx" checkout -q "$ref"
	echo "scx at $ref ($(git -C "$WORK/scx" rev-parse --short HEAD))"
	(cd "$WORK/scx" && cargo build --release -p scx_flash)
	cp "$WORK/scx/target/release/scx_flash" "$ROOT/build/baselines/scx_flash"
fi
[[ -x $ROOT/build/baselines/scx_flash ]] && echo "scx_flash built"

step "CPU frequency governor"
if command -v cpupower >/dev/null && [[ -d /sys/devices/system/cpu/cpu0/cpufreq ]]; then
	sudo cpupower frequency-set -g performance >/dev/null && echo "governor set to performance"
else
	echo "no cpufreq control on this machine (normal for some instances)"
fi

step "machine info"
mkdir -p "$ROOT/results"
WORK=$WORK "$ROOT/eval/setup/machine_info.sh" | tee "$ROOT/results/machine_info.txt"

step "correctness checks"
sudo "$ROOT/eval/setup/check_schedulers.sh"
sudo "$ROOT/tests/smoke.sh"
sudo "$ROOT/tests/weight.sh"
sudo "$ROOT/tests/starve.sh"

echo
echo "ec2_setup: done"
