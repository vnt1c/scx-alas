#!/usr/bin/env bash
set -euo pipefail

WORK=${WORK:-$HOME/work}
LINUX_VER=${LINUX_VER:-7.0}
LINUX_MAJOR=${LINUX_VER%%.*}
LINUX_SRC=$WORK/linux-$LINUX_VER

if [[ -f $LINUX_SRC/Makefile ]]; then
	echo "linux source already at $LINUX_SRC"
	exit 0
fi
mkdir -p "$WORK"
cd "$WORK"
base=https://cdn.kernel.org/pub/linux/kernel/v$LINUX_MAJOR.x
curl -fsSLO "$base/linux-$LINUX_VER.tar.xz"
curl -fsSLO "$base/sha256sums.asc"
grep " linux-$LINUX_VER.tar.xz\$" sha256sums.asc | sha256sum -c -
tar -xf "linux-$LINUX_VER.tar.xz"
rm "linux-$LINUX_VER.tar.xz"
echo "linux source at $LINUX_SRC"
