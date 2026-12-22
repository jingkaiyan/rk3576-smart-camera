#!/bin/sh
# Destructive lab fault on the staged spare only. Reinstall the signed B package after rollback.
set -eu
exec 9>/run/k7-system-slot.lock
flock -n 9
export K7_LOCK_HELD=1
disk=$(readlink -f /dev/k7-system)
test "$(cat /sys/class/block/${disk##*/}/device/cid)" = 035344534433324785c3aa35e7015c3b
test "$(cat /etc/k7-release-id)" = f112-1
k7-bootctl status | grep '^active=linear-a confirmed=linear-a trial=linear-b left=2 .*trial_boot=0 valid=11$'
test "$(readlink -f /dev/k7-root-b)" = "${disk}p7"
! grep -q " $(cat /sys/class/block/${disk##*/}p7/dev) " /proc/self/mountinfo || exit 1
dir=$(mktemp -d /run/f112.XXXXXX)
mount -t ext4 /dev/k7-root-b "$dir"
trap 'umount "$dir"' EXIT
cd "$dir/etc"
grep -qx f112-2 k7-release-id
test ! -e k7-release-id.f112-test
mv k7-release-id k7-release-id.f112-test
cd /
sync
echo "B: release marker withheld"

