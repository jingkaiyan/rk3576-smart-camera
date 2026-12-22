#!/bin/sh
# Pinned spare only, known B slot and original loader. Never install on E2.
set -eu
cd /run/f13
sha256sum -c checks
test "$(cat /etc/k7-release-id)" = e2-f12-b
grep -q '^slot=b mode=linear fit=p10 ' /data/boot/selection-last
disk=$(readlink -f /dev/k7-system)
test "$(readlink -f /dev/k7-control)" = "${disk}p11"
test "$(cat /sys/block/${disk##*/}/device/type)" = SD
test "$(cat /sys/class/block/${disk##*/}p11/start)" = 61414400
ub=${disk}p1
test "$(blockdev --getsize64 "$ub")" = 4194304
test "$(sha256sum "$ub"|cut -d' ' -f1)" = 95fb55023461d13b0cb609caf4a3b8de3345a636f7dc1cb6b31f15c069eaf3f8
test "$(stat -c %s p1.img)" = 4194304
test "$(readlink -f /dev/k7-root-a)" = "${disk}p6"
grep -Fq " $(cat /sys/class/block/${disk##*/}p7/dev) / / " /proc/self/mountinfo
exec 9>/run/k7-system-slot.lock
flock -n 9
mkdir -p /run/f13/a
mount -t ext4 /dev/k7-root-a /run/f13/a
trap 'umount /run/f13/a' EXIT
test "$(cat a/etc/k7-release-id)" = e2-f12-a
for root in /run/f13/a "";do
  dir=$root/etc/systemd
  mkdir -p "$dir/system.conf.d" "$dir/system/timers.target.wants"
  cp k7-bootctl "$root/usr/sbin/k7-bootctl"
  chmod 755 "$root/usr/sbin/k7-bootctl"
  cp k7-trial.* "$dir/system/"
  ln -sf ../k7-trial.timer "$dir/system/timers.target.wants/k7-trial.timer"
  cp watchdog.conf "$dir/system.conf.d/80-k7.conf"
done
sync
# SPL can still use the other copy during the change.
for half in 1 0;do
  dd if=p1.img of="$ub" bs=1048576 skip=$((2*half)) seek=$((2*half)) count=2
  sync
  blockdev --flushbufs "$ub"
  actual=$(dd if="$ub" bs=1048576 skip=$((2*half)) count=2 | sha256sum)
  test "$actual" = "$(dd if=p1.img bs=1048576 skip=$((2*half)) count=2 | sha256sum)"
  echo "p1 copy $half verified"
done
sha256sum "$ub"
sync
