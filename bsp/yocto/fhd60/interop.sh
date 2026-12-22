#!/bin/sh
set -eu
base=/run/fhd-test
cd "$base"
b=/opt/rk3576/bin
units=/run/systemd/system
drop(){
  mkdir -p "$units/$1.service.d"
  cat >"$units/$1.service.d/zz-fhd.conf"
}
for n in rk3576-signal rk3576-srt-link rk3576-srt-direct rk3576-srt-control;do
 drop "$n" <<EOF
[Service]
BindReadOnlyPaths=$base/creds:/data/device
EOF
done
sed -e 's|3840x2160|1920x1080|' -e '/K7_CAPTURE_ROLE/s/$/ RKROBOT_UPLINK_SIZE=1080p/' -e "/^ExecStart=/i BindReadOnlyPaths=$base/dma_capture_service:$b/dma_capture_service" k7-aux.service >"$units/k7-aux.service"
sed -e 's|stream_service" feed|stream_service" publish --endpoint-file /run/fhd-test/creds/publish.url --microphone|' "$b/f12-panel.sh" > launch
drop rk3576-camera-monitor <<EOF
[Unit]
Wants=k7-aux.service
[Service]
ExecStart=
ExecStart=/bin/sh $base/launch
Environment=K7_AUX_SOCKET=/run/rk3576-monitor/aux.sock K7_AUX_SIZE=720p K7_AUX_FULL_AI=1 K7_DEMAND=1 K7_PREROLL=1
BindReadOnlyPaths=
BindReadOnlyPaths=$base/dma_capture_service:$b/dma_capture_service $base/monitor_service:$b/monitor_service $base/stream_service:$b/stream_service
BindReadOnlyPaths=/run/k7-live/model.rknn:/opt/rk3576/models/yolo26n-rk3576-mixed-384-head/model.rknn
EOF
drop rk3576-camera-substreams <<EOF
[Unit]
ConditionFileNotEmpty=
ConditionFileNotEmpty=$base/creds/substream.key
After=k7-aux.service
PartOf=rk3576-camera-monitor.service
[Service]
ExecStart=
ExecStart=$b/camera_substreams /dev/video52 $base/creds/substream.key
BindReadOnlyPaths=$base/camera_substreams:$b/camera_substreams
Environment=K7_AUX_SOCKET=/run/rk3576-monitor/aux.sock K7_AUX_SIZE=720p K7_AUX_RATE=30
EOF
# Use the temporary board identity. Never bind a relay to the LAN wildcard.
tail_ip=$("$base/tailscale" --socket=/run/k7-c2.sock ip -4)
case "$tail_ip" in 100.*) ;; *) echo "Tailnet offline" >&2; exit 1;; esac
drop k7-srt-udp@ <<EOF
[Service]
ExecStart=
ExecStart=$b/srt_udp_proxy $tail_ip 10.16.48.202 %i
EOF
systemctl daemon-reload
systemctl restart k7-srt-udp@34610 k7-srt-udp@34612
systemctl start rk3576-srt-control rk3576-srt-direct rk3576-srt-link rk3576-signal
systemctl stop rk3576-panel rk3576-camera-substreams rk3576-camera-monitor
systemctl start rk3576-camera-monitor rk3576-panel rk3576-camera-substreams

