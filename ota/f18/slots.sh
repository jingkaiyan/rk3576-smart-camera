#!/bin/sh
# Controlled spare-card benchmark. No U-Boot backend and no real writable slots.
set -eu
cd /run/f18
umask 077
k7-bootctl status |grep '^active=linear-a confirmed=linear-a trial=- .*trial_boot=0 valid=11$'
k7-trust
disk=$(readlink -f /dev/k7-system)
test "$(readlink -f /dev/k7-root-a)" = "${disk}p6"
test "$(readlink -f /dev/k7-root-b)" = "${disk}p7"
test "$(awk '/MemAvailable/{print $2}' /proc/meminfo)" -gt 2457600
mkdir slots
mount -t tmpfs -o size=1376m,mode=0700,nosuid,nodev tmpfs slots
sed -e 's/bootloader=custom/bootloader=noop/' -e 's|data-directory=.*|data-directory=/run/f18/metadata|' -e '/^\[handlers\]/,$d' /etc/rauc/system.conf >slots.conf
printf '\n[streaming]\nsandbox-user=nobody\n' >>slots.conf
pair() {
    name=$1;pa=$2;pb=$3;mb=$4
    a=$(losetup -r -f --show --sizelimit "$((mb*1048576))" "${disk}p$pa")
    echo "$a" >>loops
    test "$(blockdev --getro "$a")" = 1
    dd if="${disk}p$pb" of="slots/$name" bs=1048576 count="$mb"
    test "$(stat -c %s slots/$name)" = "$((mb*1048576))"
    b=$(losetup -f --show "$PWD/slots/$name")
    echo "$b" >>loops
    test "$(cat /sys/block/${b##*/}/loop/backing_file)" = "$PWD/slots/$name"
    for i in 0 1;do
      if [ "$i" = 0 ];then dev=$a;boot=A;else dev=$b;boot=B;fi
      printf '\n[slot.%s.%s]\ndevice=%s\ntype=raw\ninstall-same=true\n' "$name" "$i" "$dev"
      if [ "$name" = rootfs ];then echo bootname=$boot;else echo parent=rootfs.$i;fi
    done >>slots.conf
}
pair rootfs 6 7 992
pair linear 3 10 64
pair hdr 12 13 64
echo SLOTS_OK
