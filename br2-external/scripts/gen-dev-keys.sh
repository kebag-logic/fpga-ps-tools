#!/bin/sh
# Make a development key set for RAUC bundles: a CA (its certificate goes
# into the image as the keyring) and a signing key and certificate issued by
# it. For development only. Keep the directory out of any repository.
# usage: gen-dev-keys.sh <new directory>
set -eu
dir=${1:?usage: gen-dev-keys.sh <new directory>}
[ ! -e "$dir/ca.key.pem" ] || { echo "$dir already has keys, not overwriting" >&2; exit 1; }
mkdir -p "$dir"
umask 077
cd "$dir"
openssl req -x509 -newkey rsa:4096 -nodes -sha256 -days 3650 \
	-subj "/O=MYD-Y7Z020 development/CN=MYD-Y7Z020 RAUC development CA" \
	-addext "basicConstraints=critical,CA:TRUE" \
	-addext "keyUsage=critical,keyCertSign,cRLSign" \
	-keyout ca.key.pem -out ca.cert.pem
openssl req -newkey rsa:4096 -nodes -sha256 \
	-subj "/O=MYD-Y7Z020 development/CN=MYD-Y7Z020 RAUC development signing" \
	-keyout dev.key.pem -out dev.csr.pem
printf 'basicConstraints=CA:FALSE\nkeyUsage=critical,digitalSignature\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid\n' > dev.ext
openssl x509 -req -sha256 -days 3650 -in dev.csr.pem \
	-CA ca.cert.pem -CAkey ca.key.pem -CAcreateserial \
	-extfile dev.ext -out dev.cert.pem
chmod 0644 ca.cert.pem dev.cert.pem
openssl verify -CAfile ca.cert.pem dev.cert.pem
echo "Keyring (goes into the image): $dir/ca.cert.pem"
echo "Signing: $dir/dev.cert.pem and $dir/dev.key.pem (keep private)"
