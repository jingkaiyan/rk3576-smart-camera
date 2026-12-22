#!/bin/bash
set -euo pipefail
umask 077
cd build/f111
f=f111-a.raucb
../f14/hostbuild/rauc info --conf=verify.conf --keyring=5/ring.pem --output-format=shell "$f" >info
for field in "MF_COMPATIBLE='kickpi-k7-f13'" "MF_VERSION='1.12.0'" "MF_FORMAT='verity'" "MF_IMAGES='3'" "IMAGE_NAME_0='rootfs.img'" "IMAGE_NAME_1='linear-a.img'" "IMAGE_NAME_2='hdr-a.img'";do
 grep -Fxq "RAUC_$field" info
done
sha=$(sha256sum "$f"|cut -d' ' -f1)
now=$(date +%s)
printf 'K7TEST1 kickpi-k7-f13 stable A 1.12.0 %s %s %s %s\n' "$(stat -c%s "$f")" "$sha" "$((now-60))" "$((now+604740))" >offer.new
openssl dgst -sha256 -sign "$HOME/.local/share/k7-f16-lab/manifest.key" offer.new |openssl base64 -A >signature
cat signature >>offer.new
echo >>offer.new
mv offer.new offer
head -1 offer
