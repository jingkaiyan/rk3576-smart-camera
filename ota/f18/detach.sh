#!/bin/sh
set -eu
cd /run/f18
exec 9>/run/k7-system-slot.lock
flock -n 9 || exit 75
test "$(stat -f -c %T slots)" = tmpfs
test "$(wc -l <loops)" -eq 6
i=0
while read -r dev;do
    i=$((i+1))
    test "$dev" = "$(grep '^device=' slots.conf|sed -n "${i}p"|cut -d= -f2)"
    file=$(cat "/sys/block/${dev##*/}/loop/backing_file")
    case "$file" in
      /run/f18/slots/rootfs|/run/f18/slots/linear|/run/f18/slots/hdr) ;;
      /dev/mmcblk*p*) test "$(blockdev --getro "$dev")" = 1;;
      *) exit 1;;
    esac
done <loops
while read -r dev;do losetup -d "$dev";done <loops
umount /run/f18/slots
rmdir slots
rm loops
echo DETACHED
