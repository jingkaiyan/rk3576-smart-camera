#!/bin/sh
set -eu
dest=${1:-}
units=${2:-/etc/systemd/system}
mkdir -p "$dest/usr/sbin" "$dest/etc" "$dest$units"
cp k7-resources "$dest/usr/sbin/"
chmod 755 "$dest/usr/sbin/k7-resources"
cp k7-resource.pub "$dest/etc/"
cp k7-resources.service "$dest$units/"
for role in camera-monitor panel events;do
    target="$dest$units/rk3576-$role.service.d"
    mkdir -p "$target"
    cp k7-bind.conf "$target/99-k7-resources.conf"
done
