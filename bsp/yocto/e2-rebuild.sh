#!/bin/bash
set -euo pipefail
cd /home/yf_disk/jky/rk3576-yocto/e2
r=build/tmp/work/kickpi_k7-poky-linux/k7-camera-image/1.0/rootfs
base=build/tmp/deploy/images/kickpi-k7/k7-camera-image-kickpi-k7.rootfs
snapshot() {
  cp -L "$base.manifest" "release/$1.manifest"
  (cd "$r"; find opt usr/bin/rkaiq_3A_server etc/systemd/system -type f -print0|sort -z|xargs -0 sha256sum) > "release/$1.sha256"
  (cd "$r"; find opt etc/systemd/system -type l -printf '%p %l\n' |sort) >"release/$1.links"
}
mkdir -p release
snapshot first
gzip -n -1c "$base.ext4" >release/release.ext4.gz
(cd release;sha256sum release.ext4.gz >release.sha256)
bash e2-build.sh -c clean k7-runtime k7-uplink k7-config rkmon k7-camera-image
bash e2-build.sh -f -c compile k7-runtime
bash e2-build.sh
snapshot second
for suffix in links manifest sha256;do diff -u "release/first.$suffix" "release/second.$suffix";done
echo E2_REBUILD_MATCH
