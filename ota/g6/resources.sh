#!/bin/bash
# Test the packaged selector with file-backed paths and disposable signatures.
set -euo pipefail
d=$(mktemp -d "$PWD/build/g6/abi.XXXXXX")
trap 'rm -rf "$d"' EXIT
img=( "$PWD"/build/g6/artifacts/*rootfs.ext4 )
fs=$PWD/build/g5/host/bin/debugfs
readfile(){ "$fs" -R "cat /$1" "${img[0]}" 2>/dev/null; }
cd "$d"
mkdir -p etc data/k7-resources/g1 run
readfile etc/k7-media.sha256 >etc/k7-media.sha256
grep -q '^K7-ABI2 ' etc/k7-media.sha256
while read -r sum path;do
 [[ $path == etc/k7-media.env || $path == opt/* ]] && [[ $path != *..* ]] || exit 1
 mkdir -p "$(dirname "$path")"
 readfile "$path" >"$path"
done < <(tail -n +2 etc/k7-media.sha256)
readfile usr/sbin/k7-resources | sed -e "s@cd / @cd $d @;s@/etc/k7-@$d/etc/k7-@g;s@/run/k7-@$d/run/k7-@g;s@/data/k7-@$d/data/k7-@g" \
 -e '/mountinfo/d;/^test .*id -u/d;/^test .*0:700/d' >resource
abi=$(sh resource abi)
test "${#abi}" = 64
openssl ecparam -name prime256v1 -genkey -noout -out key
openssl pkey -in key -pubout -out etc/k7-resource.pub
(
 cd data/k7-resources/g1
 echo ui >video_ui; echo svc >monitor_service; echo model >model.rknn
 chmod +x video_ui monitor_service
 echo "K7R1 1 rk3576-yolo26-384-v1 $abi $(sha256sum video_ui monitor_service model.rknn|cut -d' ' -f1|paste -sd' ')" >manifest
 openssl dgst -sha256 -sign "$d/key" -out manifest.sig manifest
 echo '1 0 1' >../state
)
sh resource prepare
test -L run/k7-live
echo bad >>opt/k7-media/lib/librknnrt.so
sh resource prepare
test ! -L run/k7-live
readfile opt/k7-media/lib/librknnrt.so >opt/k7-media/lib/librknnrt.so
echo broken >>data/k7-resources/g1/model.rknn
sh resource prepare
test ! -L run/k7-live
echo model >data/k7-resources/g1/model.rknn
sed -i 's/tasks=2/tasks=3/' etc/k7-media.sha256
sh resource prepare
test ! -L run/k7-live
rm etc/k7-media.sha256
if sh resource abi;then exit 1;fi
echo "PASS signed resources, changed firmware, model, schema, missing ABI"
