#!/bin/bash
# Deployment for the identified K7 SD only. Run in slot A after e2-backup-b.sh.
set -euo pipefail
exec 9>/run/k7-system-slot.lock
flock -n 9
cd /data/e2-rollback
dev=/dev/k7-root-b
root=/run/k7-e2-stage
[ "$(cat /etc/k7-slot)" = a ]
[ "$(cat /data/boot/state)" = 'active a a' ]
[ "$(readlink -f "$dev")" = /dev/mmcblk1p7 ]
[ "$(cat /sys/class/block/mmcblk1p7/size)" = 10485760 ]
[ "$(blkid -s PARTUUID -o value "$dev")" = 8df6d2a5-93ad-5ccb-a32b-b489dc8420d7 ]
[ "$(cat /sys/block/mmcblk1/device/type)" = SD ]
[ -s SHA256SUMS ] && [ -s b.img ] || exit 1
[ "$(stat -c %s b.img)" = 5368709120 ]
[ -s release.sha256 ]
sha256sum -c release.sha256
if grep -q " $(cat /sys/class/block/mmcblk1p7/dev) " /proc/self/mountinfo; then exit 1; fi
mkdir -p "$root"
if mountpoint -q "$root"; then exit 1; fi
if [ "${1:-}" = write ]; then
    # Never write compressed data directly to the block device.
    gzip -dc release.ext4.gz >release.raw
    size=$(stat -c %s release.raw)
    ((size>268435456 && size<=5368709120 && size%1024==0))
    e2fsck -fn release.raw
    sha256sum -c SHA256SUMS
    dd if=release.raw of="$dev" bs=1M
    sync
    expected=$(sha256sum release.raw |cut -d' ' -f1)
    actual=$(dd if="$dev" bs=1024 count=$((size/1024)) |sha256sum|cut -d' ' -f1)
    test "$actual" = "$expected"
    echo "raw_readback=$actual"
    tune2fs -U random -L k7-root-b "$dev"
    e2fsck -fp "$dev" || test "$?" = 1
    resize2fs "$dev"
fi
mount "$dev" "$root"
trap 'umount "$root"' EXIT
test -s "$root/etc/k7-media.sha256"
test ! -e "$root/opt/k7-compat"
grep -q '^ID=k7$' "$root/etc/os-release"
grep -q '^jky:' "$root/etc/passwd"
test -x "$root/usr/sbin/k7-system-slot"
mkdir -p "$root"/{root/.ssh,usr/libexec,data,etc/systemd/system/timers.target.wants}
chmod 700 "$root/root/.ssh"
cp -p /etc/ssh/ssh_host_* "$root/etc/ssh/"
cp -p /root/.ssh/authorized_keys "$root/root/.ssh/"
cp -p /etc/machine-id "$root/etc/machine-id"
printf 'b\n' >"$root/etc/k7-slot"
sed 's/^PARTUUID=[^ ]*/PARTUUID=8df6d2a5-93ad-5ccb-a32b-b489dc8420d7/' /etc/fstab >"$root/etc/fstab"
cp -p /usr/libexec/k7-trial-check "$root/usr/libexec/"
cp -p /etc/systemd/system/k7-yocto-trial.{service,timer} "$root/etc/systemd/system/"
ln -sfn ../k7-yocto-trial.timer "$root/etc/systemd/system/timers.target.wants/k7-yocto-trial.timer"
chroot "$root" /bin/sh -e <<'CHECK'
test -x /sbin/init
test -e /etc/systemd/system/sockets.target.wants/sshd.socket
for f in rk3576-camera-startup rkaiq_3A rk3576-srt-control rk3576-srt-direct rk3576-srt-link rk3576-signal k7-tail k7-srt-udp@34610 k7-srt-udp@34611 k7-srt-udp@34612; do
    test -e "/etc/systemd/system/multi-user.target.wants/$f.service" || { echo "missing $f"; exit 1; }
done
test -e /opt/rk3576/lib/gstreamer-1.0/libgstrockchipmpp.so
test -e /usr/lib/systemd/system/k7-iq-select.service
for exe in /usr/bin/rkaiq_3A_server /usr/bin/k7-gst-plugin-scanner /usr/bin/media-ctl /usr/bin/v4l2-ctl /opt/rk3576/bin/*; do
    case "$exe" in */k7-*|*/perf) continue;; esac
    echo "ABI $exe"
    /lib/ld-linux-aarch64.so.1 --list "$exe" >/dev/null
done
/usr/bin/media-ctl --help >/dev/null
/usr/bin/v4l2-ctl --version
CHECK
sync
echo E2_STAGE_OK
