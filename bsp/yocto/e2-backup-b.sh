#!/bin/sh
set -eu
umask 077
cd /data
test "$(cat /etc/k7-slot)" = a
test "$(cat boot/state)" = 'active a a'
test "$(readlink -f /dev/k7-root-b)" = /dev/mmcblk1p7
test "$(cat /sys/class/block/mmcblk1p7/size)" = 10485760
test "$(cat /sys/class/block/mmcblk1p7/partition)" = 7
! grep -q " $(cat /sys/class/block/mmcblk1p7/dev) " /proc/self/mountinfo || exit 1
test "$(df -k /data|awk 'END{print $4}')" -gt 8500000
mkdir e2-rollback
cd e2-rollback
cp /data/boot/state prior-state
dd if=/dev/k7-root-b of=b.img.partial bs=4M
sync
test "$(stat -c %s b.img.partial)" = 5368709120
sha256sum /dev/k7-root-b |sed 's@/dev/k7-root-b@b.img.partial@' >verify
sha256sum -c verify
mv b.img.partial b.img
sed 's/b.img.partial/b.img/' verify >SHA256SUMS
sync
