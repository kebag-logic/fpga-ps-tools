#!/bin/sh
# Merge the board's rootfs.defconfig with the SD card fragment.
# usage: RAUC_KEY_DIR=<key directory> br2-external/configure.sh <output directory>
# The key directory holds ca.cert.pem (the keyring that goes into the image),
# dev.cert.pem and dev.key.pem (to sign bundles). Make a development set with
# br2-external/scripts/gen-dev-keys.sh. It stays out of the repository: only
# the output directory's .config records where it is.
set -eu
top=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: configure.sh <output directory>}
keys=${RAUC_KEY_DIR:?set RAUC_KEY_DIR to the RAUC key directory (see scripts/gen-dev-keys.sh)}
keys=$(cd "$keys" && pwd)
mkdir -p "$out"
out=$(cd "$out" && pwd)
printf 'BR2_ROOTFS_POST_SCRIPT_ARGS="%s"\n' "$keys" > "$out/rauc-keys.fragment"
cd "$top/bsp/rootfs"
BR2_EXTERNAL="$top/br2-external" support/kconfig/merge_config.sh -m -O "$out" \
	"$top/bsp/boards/myir-z7020/rootfs.defconfig" "$top/br2-external/configs/sdcard.fragment" \
	"$out/rauc-keys.fragment"
make O="$out" BR2_EXTERNAL="$top/br2-external" olddefconfig
