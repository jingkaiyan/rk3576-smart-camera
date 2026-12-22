#!/bin/sh
# Per-service isolation only, never change camera or system mounts.
set -eu
probe=${1:-/usr/sbin/k7-health}
bin=${2:-/usr/sbin/k7-probe}
d=$(mktemp -d /run/k7-fault.XXXXXX)
trap 'rm -f "$d/result" "$d/people.json"; rmdir "$d"' EXIT
reject(){
    echo "Testing $1"
    if systemd-run --wait --pipe -p "$1" "$probe" >"$d/result" 2>&1;then cat "$d/result";exit 1;fi
    cat "$d/result"
    grep -F "FAIL $2" "$d/result"
}
reject ReadOnlyPaths=/data 'data create'
reject InaccessiblePaths=/dev/snd/pcmC0D0c 'ES8388 open'
reject InaccessiblePaths=/proc/rkisp-vir2 'ISP mainpath'
reject InaccessiblePaths=/dev/mpp_service ''
# A separate netns also hides the ABSTRACT LOCAL socket. This models a missing encoder feed.
reject PrivateNetwork=yes "HEVC timeout"
# The real publisher atomically renames people.json. Replace the directory.
echo '{"active":true,"ready":true,"size":384,"inference":20,"frame":10,"input":"1"}' >"$d/people.json"
if systemd-run --wait --pipe -p "BindReadOnlyPaths=$d:/run/rk3576-monitor" /bin/sh -c '
 set -a; . /etc/k7-media.env
 LD_LIBRARY_PATH=/opt/k7-media/lib:/opt/rk3576/lib
 GST_REGISTRY=/run/k7-probe.registry
 exec "$1"' sh "$bin" >"$d/result" 2>&1;then exit 1;fi
grep -F 'FAIL stale AI' "$d/result"
systemd-run --wait --pipe -p 'RestrictAddressFamilies=AF_UNIX AF_NETLINK' \
 -p InaccessiblePaths=/sys/class/drm/card0-HDMI-A-1/status "$probe"
