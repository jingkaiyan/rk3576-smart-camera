#!/bin/sh
# Run in the image staging tree, before slot signing. Do not edit a live slot.
set -eu
r=${1:?rootfs staging tree}
test "$(realpath "$r")" != /
d=$(dirname "$0")
units="$r/etc/systemd/system"
bin="$r/opt/rk3576/bin"
artifacts=${2:?directory containing the matching four AArch64 executables}
test -f "$bin/k7-panel.sh"
for n in monitor_service dma_capture_service camera_substreams stream_service; do
    test -x "$artifacts/$n"
    LC_ALL=C readelf -h "$artifacts/$n" | grep -q 'Machine:.*AArch64'
    grep -aq K7_AUX_SOCKET "$artifacts/$n"
done
grep -aq K7_CAPTURE_ROLE "$artifacts/dma_capture_service"
grep -aq K7_AUX_RATE "$artifacts/monitor_service"
grep -aq K7_AUX_RATE "$artifacts/camera_substreams"
for n in monitor_service dma_capture_service camera_substreams stream_service; do
    install -m 0755 "$artifacts/$n" "$bin/$n"
done
grep -q -- '--camera-profile 4k60' "$bin/k7-panel.sh"
install -m 0755 "$d/k7-load-policy" "$bin/k7-load-policy"
install -m 0644 "$d/k7-aux.service" "$units/k7-aux.service"
for name in monitor substreams; do
    dir="$units/rk3576-camera-$name.service.d"
    mkdir -p "$dir"
    install -m 0644 "$d/$name.conf" "$dir/zz-aux720.conf"
done
# Keep the original panel and snapshots unless explicitly requested.
dir="$units/rk3576-panel.service.d"
if [ "${K7_PANEL_FROM_AUX:-0}" != 1 ]; then
    test ! -f "$dir/zz-aux720.conf" || { echo "rebuild from a clean staging tree" >&2; exit 1; }
    exit 0
fi
mkdir -p "$dir"
sed 's/--camera-profile 4k60/--camera-profile 720p/' "$bin/k7-panel.sh" >"$bin/k7-panel-aux.sh"
cat >"$dir/zz-aux720.conf" <<'UNIT'
[Service]
Environment=RKROBOT_DMA_SOCKET=/run/rk3576-monitor/aux.sock RKROBOT_UPLINK_SIZE=720p
ExecStart=
ExecStart=/bin/sh /opt/rk3576/bin/k7-panel-aux.sh
UNIT
