#!/bin/bash
set -euo pipefail
umask 077
cd "$(dirname "$0")/../../build/f14"
slot=${1:-b}
case "$slot" in a) linear=linear-a-release;; b) linear=linear-b;; *) exit 64;; esac
out=f14-$slot.raucb
test ! -e "$out"
test -f bundle/rootfs.img
test "$(stat -c %a sign/dev.key)" = 600
dir=$(mktemp -d ./signed.XXXXXX)
trap 'rm -f "$dir"/*.img "$dir/manifest.raucm"; rmdir "$dir"' EXIT
size=$(stat -c %s bundle/rootfs.img)
if ((size%4096));then
    cp --sparse=always bundle/rootfs.img "$dir/rootfs.img"
    truncate -s $(((size+4095)/4096*4096)) "$dir/rootfs.img"
else
    ln bundle/rootfs.img "$dir/rootfs.img"
fi
ln "$linear/boot.img" "$dir/linear-$slot.img"
ln "hdr2-$slot/boot.img" "$dir/hdr-$slot.img"
for img in "$dir"/*.img;do
 size=$(stat -c %s "$img")
 ((size>0 && size%4096==0))
done
cat >"$dir/manifest.raucm" <<MANIFEST
[update]
compatible=kickpi-k7-f13
version=1.4.0
[bundle]
format=verity
[image.rootfs]
filename=rootfs.img
[image.linear]
filename=linear-$slot.img
[image.hdr]
filename=hdr-$slot.img
MANIFEST
hostbuild/rauc bundle --cert=sign/dev.crt --key=sign/dev.key --mksquashfs-args="-comp gzip -processors 3" "$dir" "$out"
hostbuild/rauc info --keyring=sign/dev.crt "$out"
sha256sum "$out"
