#!/bin/bash
# K7 laboratory only. Use the existing device-trusted signing leaf and ring.
set -euo pipefail
umask 077
root=$PWD
v=$1
[[ "$v" =~ ^1\.14\.5$ ]]
test -x /usr/bin/qemu-aarch64
out=$(realpath "$2")
slot=$3
[[ $slot == a || $slot == b ]]
bash ota/g6/check-fit-init.sh "$out/artifacts"
src=$out/artifacts/k7-unsigned/$slot
(cd "$out/artifacts/k7-unsigned";sha256sum --quiet -c SHA256SUMS)
grep -Fxq "version=$v" "$src/manifest.raucm"
for name in rootfs.img linear-$slot.img hdr-$slot.img;do
 test -f "$src/$name"
 grep -Fxq "filename=$name" "$src/manifest.raucm"
done
s=$HOME/.local/share/k7-f15-lab/signer
dest=$out/signed-$slot
mkdir -m700 "$dest"
r=$root/build/f14/hostbuild/rauc
ring=$root/build/f112/5/ring.pem
cfg=$root/build/f112/verify.conf
bwrap --unshare-all --die-with-parent --clearenv --setenv PATH /usr/bin:/bin \
 --ro-bind /usr /usr --symlink usr/lib /lib --symlink usr/lib64 /lib64 --symlink usr/bin /bin \
 --ro-bind /etc/ssl /etc/ssl --proc /proc --dev /dev --tmpfs /tmp \
 --ro-bind "$s/c.key" /sign/key --ro-bind "$s/c.crt" /sign/cert \
 --ro-bind "$r" /rauc --ro-bind "$src" /src --bind "$dest" /out --chdir /out \
 /bin/sh -ec 'mkdir /dev/shm/job;cp /src/* /dev/shm/job/; /rauc bundle --cert=/sign/cert --key=/sign/key --mksquashfs-args="-comp gzip -processors 3" /dev/shm/job /out/candidate.raucb'
cd "$dest"
file=candidate.raucb
"$r" info --conf="$cfg" --keyring="$ring" --output-format=shell "$file" >info
grep -Fxq "RAUC_MF_VERSION='$v'" info
grep -Fxq "RAUC_MF_FORMAT='verity'" info
grep -Fxq "RAUC_MF_IMAGES='3'" info
"$r" extract --conf="$cfg" --keyring="$ring" "$file" unpacked
for name in rootfs.img linear-$slot.img hdr-$slot.img;do
 cmp "$src/$name" "unpacked/$name"
done
rm -f unpacked/{manifest.raucm,rootfs.img,linear-$slot.img,hdr-$slot.img}
rmdir unpacked
sha=$(sha256sum "$file"|cut -d' ' -f1)
mv "$file" "$sha.raucb"
python3 "$root/ota/f17/index.py" "$sha.raucb"
now=$(date +%s)
printf 'K7TEST1 kickpi-k7-f13 stable %s %s %s %s %s %s\n' "${slot^^}" "$v" "$(stat -c%s "$sha.raucb")" "$sha" "$((now-60))" "$((now+604740))" >body
pub=$root/bsp/meta-rk3576-product/recipes-core/k7-ota/files/manifest.pub
openssl dgst -sha256 -sign "$HOME/.local/share/k7-f16-lab/manifest.key" -out sig body
openssl dgst -sha256 -verify "$pub" -signature sig body
{ cat body;openssl base64 -A -in sig;echo; } >offer
head -1 offer
echo "PASS $slot $v"
