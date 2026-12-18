#!/bin/sh
# Buildroot post-image step for the RAUC card.
# $1: images directory. $2: RAUC key directory (from configure.sh) with
# ca.cert.pem (keyring), dev.cert.pem and dev.key.pem (signing).
#
# Makes, in $1:
#   uboot-env.bin                  erased U-Boot environment (both copies)
#   myir-myd-y7z020-<ver>.raucb    signed update bundle of this root file system
#   test-bad-<ver>.raucb           signed bundle whose /sbin/init exits at
#                                  once: for testing the fallback only
#   data.ext4                      partition 4, with both bundles in /bundles
#   myir-z7020-rauc.img (+ .bmap, .sha256)
set -eu
board=$(cd "$(dirname "$0")" && pwd)
images=$1
keys=${2:?post-image: RAUC key directory missing (configure.sh RAUC_KEY_DIR=...)}
for f in ca.cert.pem dev.cert.pem dev.key.pem; do
	[ -f "$keys/$f" ] || { echo "post-image: $keys/$f missing" >&2; exit 1; }
done
export PATH="$HOST_DIR/bin:$HOST_DIR/sbin:$PATH"
version=$(date -u +%Y.%m.%d-%H%M)
work=$BUILD_DIR/rauc-bundles
rm -rf "$work"
mkdir -p "$work"

python3 "$board/pad_boot_bin.py" "$images/boot.bin" "$images/BOOT.BIN"

# Environment: both copies erased (0xff, so bmaptool writes them too). U-Boot
# then starts from its default environment, and the Xilinx board code fills in
# its run-time variables (scriptaddr, bootm_size, ...), which it skips for a
# stored environment. boot.scr saves the result on the first boot.
head -c 131072 /dev/zero | tr '\000' '\377' > "$images/uboot-env.bin"

# Path of init inside the image (merged /usr: /sbin -> usr/sbin)
if [ -L "$TARGET_DIR/sbin" ]; then init=/usr/sbin/init; else init=/sbin/init; fi

# make_bundle <name> <kind> <description> [extra debugfs commands file]
make_bundle() {
	dir=$work/$1
	mkdir -p "$dir"
	cp "$images/rootfs.ext2" "$dir/rootfs.ext4"
	printf 'version=%s\nkind=%s\n' "$version" "$2" > "$work/$1.id"
	debugfs -w -R "write $work/$1.id /etc/rauc-bundle" "$dir/rootfs.ext4" >/dev/null
	if [ $# -ge 4 ]; then
		debugfs -w -f "$4" "$dir/rootfs.ext4" >/dev/null
	fi
	cat > "$dir/manifest.raucm" <<-EOT
	[update]
	compatible=myir-myd-y7z020
	version=$version
	description=$3

	[bundle]
	format=verity

	[image.rootfs]
	filename=rootfs.ext4
	EOT
	rauc bundle --cert="$keys/dev.cert.pem" --key="$keys/dev.key.pem" \
		--keyring="$keys/ca.cert.pem" --mksquashfs-args="-comp xz" \
		"$dir" "$work/$1.raucb"
	rauc info --keyring="$keys/ca.cert.pem" "$work/$1.raucb" >/dev/null
}

make_bundle update update "MYD-Y7Z020 root file system"

# Bad bundle: init is a script that exits, so the kernel panics and, with
# panic=5, restarts. The slot is never marked good and U-Boot falls back.
cat > "$work/badinit" <<'EOT'
#!/bin/sh
echo "TEST-BAD-SLOT: this root file system has no working init (RAUC fallback test)"
exit 1
EOT
cat > "$work/bad.debugfs" <<EOT
rm $init
write $work/badinit $init
set_inode_field $init mode 0100755
set_inode_field $init uid 0
set_inode_field $init gid 0
EOT
make_bundle bad bad "TEST ONLY: does not boot (RAUC fallback test)" "$work/bad.debugfs"

rm -f "$images"/*.raucb
cp "$work/update.raucb" "$images/myir-myd-y7z020-$version.raucb"
cp "$work/bad.raucb" "$images/test-bad-$version.raucb"

# Partition 4: /data, with the bundles in /bundles
mkdir -p "$work/data/bundles"
cp "$work/update.raucb" "$work/data/bundles/myir-myd-y7z020-$version.raucb"
cp "$work/bad.raucb" "$work/data/bundles/test-bad-$version.raucb"
rm -f "$images/data.ext4"
mkfs.ext4 -q -L data -E root_owner=0:0 -d "$work/data" "$images/data.ext4" 1400M

support/scripts/genimage.sh -c "$board/genimage-sdcard.cfg"

cd "$images"
bmaptool create -o myir-z7020-rauc.img.bmap myir-z7020-rauc.img
sha256sum myir-z7020-rauc.img > myir-z7020-rauc.img.sha256
sha256sum ./*.raucb > bundles.sha256
rm -rf "$work"
