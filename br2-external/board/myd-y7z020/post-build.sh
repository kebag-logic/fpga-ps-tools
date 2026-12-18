#!/bin/sh
# Buildroot post-build step for the RAUC card.
# $1: target directory. $2: RAUC key directory (from configure.sh), which
# holds ca.cert.pem; that certificate becomes the RAUC keyring.
set -eu
target=$1
keys=${2:-}
if [ -z "$keys" ] || [ ! -f "$keys/ca.cert.pem" ]; then
	echo "post-build: no RAUC keyring. Run configure.sh with RAUC_KEY_DIR=<dir>" >&2
	echo "post-build: (make a development key set with scripts/gen-dev-keys.sh)" >&2
	exit 1
fi
install -D -m 0644 "$keys/ca.cert.pem" "$target/etc/rauc/keyring.pem"

# Read-only root: services that keep state get it on /data (S00datadirs
# creates the directories at boot).
for pair in var/db/dhcpcd:dhcpcd var/lib/seedrng:seedrng; do
	path=${pair%%:*}
	name=${pair##*:}
	rm -rf "${target:?}/$path"
	mkdir -p "$(dirname "$target/$path")"
	ln -s "/data/state/$name" "$target/$path"
done
