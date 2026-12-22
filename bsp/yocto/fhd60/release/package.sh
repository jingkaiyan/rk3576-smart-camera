#!/bin/bash
# Build from the verified Yocto A release; generate paired B FITs and RAUC bundle.
set -euo pipefail
umask 077
export PATH="$PWD/build/bsp-sdk/rootfs-display-out/host/sbin:$PATH"
o=build/fhd9
src=bsp/yocto/fhd60/release
base=build/fhd/release/rootfs.img
img=$o/release/rootfs.img
test "$(debugfs -R 'cat /etc/k7-version' "$base" 2>/dev/null)" = 1.11.3
mkdir "$o/release"
cp --sparse=always "$base" "$img"
fs(){ debugfs -w -R "$1" "$img" 2>>"$o/fs.log"; }
put(){
 local file=$1 dest=$2 mode=$3
 fs "rm $dest"
 fs "write $file $dest"
 fs "set_inode_field $dest mode 0100$mode"
 fs "set_inode_field $dest uid 0"
 fs "set_inode_field $dest gid 0"
 debugfs -R "cat $dest" "$img" 2>/dev/null | cmp - "$file"
}
echo 1.11.4 >"$o/version"
echo f111-5 >"$o/id"
put "$o/version" /etc/k7-version 644
put "$o/id" /etc/k7-release-id 644
sed -e '/^static void audio_device/i #include "bsp/yocto/fhd60/release/live.inc"' \
 -e 's/require(snd_pcm_open(\(.*\))==0,"ES8388 open");/int rc=snd_pcm_open(\1); if (rc==-EBUSY \&\& side==SND_PCM_STREAM_CAPTURE) { live_capture(); continue; } require(rc==0,"ES8388 open");/' build/fhd/probe.cpp >"$o/probe.cpp"
grep -q 'live_capture();' "$o/probe.cpp"
sed 's|d=ota/f110|d=build/fhd9|;s|o=build/f110|o=build/fhd9|' ota/f110/build.sh | bash
put "$o/k7-probe" /usr/sbin/k7-probe 755
bin=/opt/rk3576/bin
sys=/etc/systemd/system
bash bsp/yocto/fhd60/build-app.sh
for n in monitor_service stream_service camera_substreams dma_capture_service video_ui;do
 put build/fhd/current/$n "$bin/$n" 755
done
for n in tailscale tailscaled;do put build/c2/$n "$bin/$n" 755;done
put /etc/ssl/certs/ca-certificates.crt /opt/rk3576/ca-bundle.crt 644
put "$src/k7-aux.service" "$sys/k7-aux.service" 644
sed 's|"$bin/stream_service" feed|"$bin/stream_service" "$@"|' build/fhd/f12-panel.sh |
sed '/^exec /i set -- feed\nif test -s /data/k7-fhd/creds/publish.url; then set -- publish --endpoint-file /data/k7-fhd/creds/publish.url --microphone; fi' > "$o/start.sh"
sh -n "$o/start.sh"
put "$o/start.sh" "$bin/f12-panel.sh" 755
cat >"$o/main.conf" <<'EOF'
[Unit]
Wants=k7-aux.service k7-tail.service rk3576-srt-control.service rk3576-srt-link.service rk3576-srt-direct.service rk3576-signal.service
[Service]
Environment=K7_AUX_SOCKET=/run/rk3576-monitor/aux.sock K7_AUX_SIZE=720p K7_AUX_FULL_AI=1 K7_DEMAND=1 K7_PREROLL=1 RKROBOT_UPLINK_SIZE=1080p
EOF
put "$o/main.conf" "$sys/rk3576-camera-monitor.service.d/zz-fhd.conf" 644
cat >"$o/sub.conf" <<'EOF'
[Unit]
ConditionFileNotEmpty=
ConditionFileNotEmpty=/data/k7-fhd/creds/substream.key
After=k7-aux.service
[Service]
Environment=K7_AUX_SOCKET=/run/rk3576-monitor/aux.sock K7_AUX_SIZE=720p K7_AUX_RATE=30
ExecStart=
ExecStart=/opt/rk3576/bin/camera_substreams /dev/video52 /data/k7-fhd/creds/substream.key
EOF
put "$o/sub.conf" "$sys/rk3576-camera-substreams.service.d/zz-fhd.conf" 644
for n in rk3576-srt-control rk3576-srt-link rk3576-srt-direct rk3576-signal;do
 debugfs -R "cat $sys/$n.service" "$base" 2>/dev/null | sed '/^\[Unit\]/a ConditionFileNotEmpty=/data/k7-fhd/creds/p2p.key
 /^\[Service\]/a BindReadOnlyPaths=/data/k7-fhd/creds:/data/device' >"$o/$n"
 grep -q '^ExecStart=' "$o/$n"
 put "$o/$n" "$sys/$n.service" 644
done
cat >"$o/tail" <<'EOF'
[Unit]
Description=K7 private identity
After=network.target
ConditionFileNotEmpty=/data/k7-fhd/tail/state
Wants=k7-srt-udp@34610.service k7-srt-udp@34612.service
StartLimitIntervalSec=0
[Service]
Environment=SSL_CERT_FILE=/opt/rk3576/ca-bundle.crt
ExecStart=/opt/rk3576/bin/tailscaled --statedir=/data/k7-fhd/tail --state=/data/k7-fhd/tail/state --socket=/run/k7-c2.sock --tun=k7tail0 --port=0
Restart=always
RestartSec=5
UMask=0077
EOF
put "$o/tail" "$sys/k7-tail.service" 644
cat >"$o/proxy" <<'EOF'
#!/bin/sh
set -eu
b=/opt/rk3576/bin
ip=$("$b/tailscale" --socket=/run/k7-c2.sock ip -4)
case "$ip" in 100.*) exec "$b/srt_udp_proxy" "$ip" 10.16.48.202 "$1";; *) exit 1;; esac
EOF
put "$o/proxy" "$bin/k7-private-udp" 755
debugfs -R "cat $sys/k7-srt-udp@.service" "$base" 2>/dev/null |sed 's|^ExecStart=.*|ExecStart=/opt/rk3576/bin/k7-private-udp %i|;s|^RequiresMountsFor=.*|ConditionFileNotEmpty=/data/k7-fhd/tail/state\nStartLimitIntervalSec=0|' >"$o/udp"
put "$o/udp" "$sys/k7-srt-udp@.service" 644
e2fsck -fn "$img"
cp build/fhd/verify.conf "$o/"
cp -r build/fhd/5 "$o/"
sed -e 's|build/f14|build/fhd9/release|g;s/f14-1/f111-5/g;s/else "ab"/else "b"/;s|"build/f1/kernel/arch/arm64/boot/Image"|"build/fhd/ab-kernel/arch/arm64/boot/Image" if mode=="linear" else "build/f1/kernel/arch/arm64/boot/Image"|' ota/f14/fit.py |python3 -
ln "$o/release/linear-b/boot.img" "$o/release/linear-b.img"
ln "$o/release/hdr2-b/boot.img" "$o/release/hdr-b.img"
cmp "$o/release/linear-b/kernel" build/fhd/release/linear-a-release/kernel
sed 's/f110/fhd9/g;s/1\.10\.0/1.11.4/g' build/f110/signer.py >"$o/signer.py"
sed 's/f110/fhd9/g' build/f110/serve.sh >"$o/serve.sh"
id=$(python3 "$o/signer.py" digest)
bash "$o/serve.sh" "$id" >"$o/sign.log" 2>&1 &
p=$!
for i in {1..30};do [ -S "$o/sign.sock" ] && break;sleep .1;done
python3 "$o/signer.py" request "$id"
wait "$p"
sha256sum "$o/fhd9-b.raucb"
