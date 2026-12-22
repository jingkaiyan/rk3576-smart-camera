#!/bin/sh
# Read-only checks. Confirmation is a separate operation.
set -eu
test "$(cat /etc/k7-release-id)" = f14-1
grep -Fx 'slot=b mode=linear fit=p10 release=f14-1' /data/boot/selection-last
test -c /dev/mapper/control && test -b /dev/nbd0 || exit 1
disk=$(readlink -f /dev/k7-system)
test "$(readlink -f /dev/k7-active)" = "${disk}p7"
test "$(readlink -f /dev/k7-boot)" = "${disk}p10"
id=$(cat "/sys/class/block/${disk##*/}p7/dev")
awk -v id="$id" '$3==id && $5=="/" {ok=1} END{exit !ok}' /proc/self/mountinfo
k7-bootctl status |grep '^active=linear-b .* valid=11$'
rauc status |grep 'Booted from: rootfs.1 (B)'
systemctl is-active rk3576-camera-monitor
systemctl is-active rk3576-panel
pidof video_ui
pidof monitor_service
if ! test -s /data/device/substream.key;then
 systemctl show rk3576-camera-substreams -p NRestarts |grep '^NRestarts=0$'
fi
frame() {
 grep rkisp_mainpath /proc/rkisp-vir2 |grep 3840x2160 |sed -n 's/.*frame:\([0-9]*\) .*/\1/p'
}
a=$(frame)
sleep 3
b=$(frame)
echo "mainpath frames $a -> $b"
test "$((b-a))" -ge 165
failed=$(systemctl --failed --no-legend)
test -z "$failed" || { echo "$failed"; exit 1; }
echo B_CHECK_OK
