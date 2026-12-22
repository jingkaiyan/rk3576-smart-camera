#!/bin/sh
set -eu
cd /run/f12-tools
test "$(cat /etc/k7-release-id)" = e2-f12-b
test "$(readlink -f /dev/k7-control)" = "$(readlink -f /dev/k7-system)p11"
test ! -e /data/device/publish.url
grep -q 'slot=b mode=linear' /data/boot/selection-last
mkdir -p /run/f12-inactive
mount -t ext4 /dev/k7-root-a /run/f12-inactive
trap 'umount /run/f12-inactive' EXIT
root=/run/f12-inactive sh local-profile.sh
root= sh local-profile.sh
sync
systemctl daemon-reload
