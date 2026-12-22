#!/bin/sh
set -eu
k7-system-slot status
test "$(cat /etc/k7-slot)" = b
test ! -e /opt/k7-compat
test -s /etc/k7-media.sha256
cat /etc/k7-media.sha256
for unit in sshd.socket rkaiq_3A.service rk3576-camera-monitor.service rk3576-events.service rk3576-panel.service rk3576-camera-substreams.service rk3576-srt-link.service rk3576-srt-control.service rk3576-srt-direct.service rk3576-signal.service k7-tail.service;do
    systemctl is-active --quiet "$unit" || { echo "failed $unit"; exit 1; }
done
for process in dma_capture_service stream_service monitor_service video_ui rkaiq_3A_server srt_direct camera_substreams;do
    for pid in $(pidof "$process"); do
        if grep -q /opt/k7-compat "/proc/$pid/maps"; then exit 1; fi
        grep -q '/usr/lib/libc.so.6' "/proc/$pid/maps"
        echo "$process $pid"
    done
    pidof "$process" >/dev/null
done
grep 'format: NV12' /sys/kernel/debug/dri/0/summary
grep 'format: AR24' /sys/kernel/debug/dri/0/summary
grep 'rkisp_mainpath.*3840x2160' /proc/rkisp-vir2
frame() { sed -n 's/.*"frame":\([0-9]*\).*/\1/p' /run/rk3576-monitor/people.json; }
before=$(frame)
sleep 2
after=$(frame)
test "$after" -gt "$before"
echo "AI $before -> $after"
media-ctl -p -d /dev/media0 >/dev/null
v4l2-ctl --version
/opt/rk3576/bin/perf --version
systemctl --failed --no-legend
echo E2_SMOKE_OK
