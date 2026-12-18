#!/bin/sh
# Merge the board's rootfs.defconfig with the SD card fragment.
# usage: br2-external/configure.sh <output directory>
set -eu
top=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: configure.sh <output directory>}
mkdir -p "$out"
cd "$top/bsp/rootfs"
BR2_EXTERNAL="$top/br2-external" support/kconfig/merge_config.sh -m -O "$out" \
	"$top/bsp/boards/myir-z7020/rootfs.defconfig" "$top/br2-external/configs/sdcard.fragment"
make O="$out" BR2_EXTERNAL="$top/br2-external" olddefconfig
