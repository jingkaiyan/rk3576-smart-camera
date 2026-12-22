#!/bin/sh
# One-time migration from F13 (no device mapper). Only the F12/F13 test SD.
set -eu
cd /run/f14
sha256sum -c sums
test "$(cat /etc/k7-release-id)" = e2-f12-b
k7-bootctl status |grep 'active=linear-b confirmed=linear-b trial=- .*trial_boot=0 valid=11'
disk=$(readlink -f /dev/k7-system)
test "$(cat /sys/block/${disk##*/}/device/type)" = SD
test "$(readlink -f /dev/k7-root-a)" = "${disk}p6"
test "$(readlink -f /dev/k7-boot)" = "${disk}p10"
test "$(blockdev --getsize64 "${disk}p3")" = 67108864
test "$(stat -c %s boot.img)" = 67108864
for i in 3 6; do
 id=$(cat "/sys/class/block/${disk##*/}p$i/dev")
 if grep -q " $id " /proc/self/mountinfo; then exit 1;fi
done
exec 9>/run/k7-system-slot.lock
flock -n 9
mkdir -p a
mount -t ext4 /dev/k7-root-a a
trap 'umount a' EXIT
test "$(cat a/etc/k7-release-id)" = e2-f12-a
mkdir -p a/etc/rauc
cp system.conf ca.cert.pem a/etc/rauc/
cp rauc a/usr/bin/
cp k7-bootctl k7-install k7-backend a/usr/sbin/
for phase in pre post;do cp k7-check a/usr/sbin/k7-$phase;done
chmod 755 a/usr/bin/rauc a/usr/sbin/k7-*
a/usr/bin/rauc --version
umount a
trap - EXIT
umask 077
test ! -L /data/k7-identity
mkdir -p /data/k7-identity
chmod 700 /data/k7-identity
cp /etc/ssh/ssh_host_ed25519_key /data/k7-identity/ssh_host_ed25519_key
chmod 600 /data/k7-identity/ssh_host_ed25519_key
dd if=boot.img of="${disk}p3" bs=1048576
sync
blockdev --flushbufs "${disk}p3"
test "$(sha256sum "${disk}p3"|cut -d' ' -f1)" = "$(sha256sum boot.img|cut -d' ' -f1)"
echo BOOTSTRAP_A_VERIFIED
