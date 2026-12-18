#!/bin/sh
# Buildroot post-image step: pad the boot image, then make the SD card image,
# its block map and its checksum. $1 is the images directory.
set -eu
board=$(cd "$(dirname "$0")" && pwd)
python3 "$board/pad_boot_bin.py" "$1/boot.bin" "$1/BOOT.BIN"
support/scripts/genimage.sh -c "$board/genimage-sdcard.cfg"
cd "$1"
bmaptool create -o myir-z7020-sdcard.img.bmap myir-z7020-sdcard.img
sha256sum myir-z7020-sdcard.img > myir-z7020-sdcard.img.sha256
