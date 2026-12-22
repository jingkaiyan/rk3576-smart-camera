#!/bin/bash
export PATH="$PWD/build/bsp-sdk/rootfs-display-out/host/sbin:$PATH"
# Repack the approved Yocto f110 base for the K7 24 MHz linear slot.
set -euo pipefail
umask 077
o=build/fhd
src=ota/f110
test ! -e "$o/release"
base=build/f110/rootfs.img
test "$(debugfs -R 'cat /etc/k7-version' "$base" 2>/dev/null)" = 1.10.0
sed 's/w==3840 && h==2160/w==1920 \&\& h==1080/;s/3840x2160/1920x1080/g;s/4K HEVC/1080p HEVC/g' "$src/probe.cpp" >"$o/probe.cpp"
sed 's|d=ota/f110|d=build/fhd|;s|o=build/f110|o=build/fhd|' "$src/build.sh"|bash
mkdir "$o/release"
img="$o/release/rootfs.img"
cp --sparse=always "$base" "$img"
put(){
  local file=$1 dest=$2 mode=$3
  debugfs -w -R "rm $dest" "$img" 2>/dev/null
  debugfs -w -R "write $file $dest" "$img" 2>/dev/null
  debugfs -w -R "set_inode_field $dest mode 0100$mode" "$img" 2>/dev/null
  debugfs -R "cat $dest" "$img" 2>/dev/null |cmp - "$file"
}
echo 1.11.3 >"$o/version"
echo f111-4 >"$o/id"
put "$o/version" /etc/k7-version 644
put "$o/id" /etc/k7-release-id 644
put "$o/k7-probe" /usr/sbin/k7-probe 755
bash bsp/yocto/fhd60/build-app.sh
for n in dma_capture_service stream_service monitor_service video_ui;do
 put "build/fhd/current/$n" /opt/rk3576/bin/$n 755
done
for n in k7-panel.sh f12-panel.sh;do
 path=/opt/rk3576/bin/$n
 debugfs -R "cat $path" "$base" 2>/dev/null |sed '2i export RKROBOT_UPLINK_SIZE=1080p K7_AI_ADAPTIVE=1
 s/--bitrate 24000000/--bitrate 8000000/;s/--camera-profile 4k60/--camera-profile 1080p60/' >"$o/$n"
 sh -n "$o/$n"
 put "$o/$n" "$path" 755
done
build/bsp-sdk/rootfs-display-out/host/sbin/e2fsck -fn "$img"
cp build/f110/verify.conf "$o/"
cp -r build/f110/5 "$o/"
sed -e 's|build/f14|build/fhd/release|g;s/f14-1/f111-4/g;s/else "ab"/else "a"/;s|build/f1/kernel/arch|K7ARCH|g' ota/f14/fit.py |sed 's|"K7ARCH/arm64/boot/Image"|"build/fhd/ab-kernel/arch/arm64/boot/Image" if mode=="linear" else "build/f1/kernel/arch/arm64/boot/Image"|' |python3 -
ln "$o"/release/linear-a-release/boot.img "$o"/release/linear-a.img
ln "$o"/release/hdr2-a/boot.img "$o"/release/hdr-a.img
sed 's/f110/fhd/g;s/-b\./-a./g;s/1\.10\.0/1.11.3/g' build/f110/signer.py >"$o/signer.py"
sed 's/f110/fhd/g' build/f110/serve.sh >"$o/serve.sh"
cmp "$o"/release/linear-a-release/kernel "$o"/ab-kernel/arch/arm64/boot/Image
id=$(python3 "$o/signer.py" digest)
bash "$o/serve.sh" "$id" >"$o/sign.log" 2>&1 &
p=$!
for i in {1..30};do [ -S "$o/sign.sock" ] && break;sleep .1;done
python3 "$o/signer.py" request "$id"
wait "$p"
sha256sum "$o/fhd-a.raucb"
