#!/bin/bash
set -euo pipefail
out=$PWD/build/f1/kernel
src=$PWD/build/bsp-sdk/kernel-src
export ARCH=arm64 CROSS_COMPILE=$PWD/build/bsp-sdk/rootfs-display-out/host/bin/aarch64-none-linux-gnu-
mkdir -p "$out"
test -s build/f1/running.config
"$src/scripts/kconfig/merge_config.sh" -m -O "$out" build/f1/running.config ota/k7-ota.config
make -s -C "$src" O="$out" olddefconfig
while read -r opt; do grep -Fx "$opt" "$out/.config"; done <ota/k7-ota.config
"$src/scripts/diffconfig" build/f1/running.config "$out/.config"
make -s -C "$src" O="$out" -j4 drivers/md/dm-verity-target.o drivers/md/dm.o drivers/block/nbd.o
