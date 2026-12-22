#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
src=../f14/recipes-core
out=../../build/f15
dest=$out/layer/recipes-core
mkdir -p "$dest/k7-ota/files/initial" "$dest/rauc/files"
d=$dest/k7-ota/files
cp files/k7-* "$d/"
cp "$out"/{policy.pub,identity.pem} "$d/"
cp "$out"/1/ring.* "$d/initial/"
sed '/^path=/c\path=/data/rauc/pki/current/ring.pem\ncheck-crl=true\ncheck-purpose=codesign\nallowed-signer-cns=K7 TEST release' "$src/rauc/files/system.conf" >"$dest/rauc/files/system.conf"
sed -e "/data-directory=/d" -e "s/bootloader=custom/bootloader=noop/" -e "/^\[handlers\]/,/^$/d" "$dest/rauc/files/system.conf" >"$out/verify.conf"
sed '/^rauc install/i k7-trust' "$src/k7-ota/files/k7-install" >"$d/k7-install"
sed '/^mask=0/i k7-trust\nk7-version-check "$K7_VERSION" "$(cat /etc/k7-version)" "$(cat /data/rauc/version-$RAUC_CURRENT_BOOTNAME)"' "$src/k7-ota/files/k7-check" | sed '/^test "$mask" = 7/a if [ "${0##*/}" = k7-post ]; then\n case "$K7_TARGET" in a) dest=A;; b) dest=B;; esac\n printf "%s\\n" "$K7_VERSION" > /data/rauc/version.tmp\n sync\n mv /data/rauc/version.tmp "/data/rauc/version-$dest"\n sync\nfi' >"$d/k7-check"
sed -i '/^k7-trust$/a K7_VERSION=$(sed -n "s/^version=//p" "$RAUC_BUNDLE_MOUNT_POINT/manifest.raucm")' "$d/k7-check"
cp k7-ota_1.0.bbappend "$dest/k7-ota/"
for f in "$d"/k7-*;do sh -n "$f";done
mkdir -p "$dest/images"
sed 's/echo f14-1/echo f15-1/; /echo f15-1/a\    rm -f "$r/etc/rauc/ca.cert.pem"' "$src/images/k7-camera-image.bbappend" >"$dest/images/k7-camera-image.bbappend"
