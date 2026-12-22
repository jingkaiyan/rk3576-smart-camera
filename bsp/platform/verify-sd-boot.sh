#!/usr/bin/env bash
set -euo pipefail

expected_kernel=6.1.75-k7-trim1
expected_root=c57a3576-1116-4b53-8000-1d28000054a9
test "$(uname -r)" = "$expected_kernel"
grep -q "root=PARTUUID=$expected_root" /proc/cmdline
grep -q 'storagemedia=sd ' /proc/cmdline
root_device=$(awk '$5 == "/" { print $3 }' /proc/self/mountinfo)
test "$root_device" = "$(cat /sys/class/block/mmcblk1p6/dev)"
test "$(cat /sys/class/block/mmcblk1/device/type)" = SD
test "$(systemctl is-system-running --wait)" = running
if grep -q '^/dev/mmcblk2' /proc/self/mounts; then
    echo 'Unexpected eMMC mount' >&2
    exit 1
fi
test -z "$(systemctl --failed --no-legend --plain)"
grep -q 'autofs$' /proc/filesystems
if journalctl -b --no-pager -o cat | grep -F "Failed to find module 'autofs4'"; then
    echo 'autofs startup dependency is still missing' >&2
    exit 1
fi

test "$(cat /sys/devices/system/cpu/online)" = 0-7
test -d /sys/devices/system/cpu/cpufreq/policy0
test -d /sys/devices/system/cpu/cpufreq/policy4
test -d /sys/devices/system/cpu/cpu0/cpuidle
test -L /sys/bus/i2c/devices/8-001a/driver
test -L /sys/bus/platform/devices/27700000.npu/driver
test -c /dev/mali0
test -c /dev/rga
test -c /dev/mpp_service
grep -q 'rockchip-es8388' /proc/asound/cards

probe=$(mktemp /var/tmp/rk3576-sd-write.XXXXXX)
trap 'rm -f "$probe"' EXIT
printf '%s\n' SD_ROOTFS_RW_OK > "$probe"
test "$(cat "$probe")" = SD_ROOTFS_RW_OK
sync
echo 'SD boot, rootfs, services, power interfaces and device enumeration checks passed.'
uname -a
cat /proc/cmdline
cat /proc/sys/kernel/random/boot_id
free -h
df -h /
