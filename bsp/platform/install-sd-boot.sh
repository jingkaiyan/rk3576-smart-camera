#!/usr/bin/env bash
set -euo pipefail

expected_hash=$1
image=/tmp/rk3576-boot-next.img
release=6.1.75-k7-trim1
next=/lib/modules/.rk3576-next
previous=/lib/modules/.rk3576-before-autofs

root_device=$(awk '$5 == "/" { print $3 }' /proc/self/mountinfo)
test "$root_device" = "$(cat /sys/class/block/mmcblk1p6/dev)"
grep -q 'root=PARTUUID=c57a3576-1116-4b53-8000-1d28000054a9' /proc/cmdline
test "$(cat /sys/class/block/mmcblk1/device/type)" = SD
test "$(cat /sys/class/block/mmcblk1p3/size)" = 131072
test ! -e "$previous"
test -d "$next/$release"
printf '%s  %s\n' "$expected_hash" "$image" | sha256sum -c -
chown -R 0:0 "$next/$release"

mv "/lib/modules/$release" "$previous"
if ! mv "$next/$release" "/lib/modules/$release"; then
    mv "$previous" "/lib/modules/$release"
    exit 1
fi
rmdir "$next"
dd if="$image" of=/dev/mmcblk1p3 bs=4M conv=fsync status=none
sync
actual_hash=$(sha256sum /dev/mmcblk1p3)
test "${actual_hash%% *}" = "$expected_hash"
rm -f "$image"
echo 'SD boot partition and matching module metadata installed and verified.'
