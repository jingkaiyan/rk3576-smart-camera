#!/bin/bash
set -euo pipefail
out=$PWD/build/f1/kernel
src=$PWD/build/bsp-sdk/kernel-src
export ARCH=arm64 CROSS_COMPILE=$PWD/build/bsp-sdk/rootfs-display-out/host/bin/aarch64-none-linux-gnu-
while read -r opt; do grep -Fx "$opt" "$out/.config"; done <ota/k7-ota.config
make -s -C "$src" O="$out" -j4 Image
sha256sum "$out/arch/arm64/boot/Image"
