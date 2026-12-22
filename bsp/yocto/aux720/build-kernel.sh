#!/bin/bash
set -euo pipefail
p=$PWD/build/zddr
k=$PWD/build/bsp-sdk
base=$PWD/build/f1/kernel
file=drivers/media/platform/rockchip/cif/capture.c
test ! -e "$p/ab-kernel"
cmp "$base/.config" "$p/live.config"
cmp "$base/arch/arm64/boot/Image" build/f15/linear-a-release/kernel
cp -a --reflink=auto "$base" "$p/ab-kernel"
mkdir -p "$p/source/$(dirname "$file")"
cp "$k/kernel-src/$file" "$p/source/$file"
patch -p1 -d "$p/source" <bsp/yocto/aux720/cif-waterline.patch
bwrap --die-with-parent --ro-bind / / --dev /dev --proc /proc --tmpfs /tmp \
    --bind "$p/ab-kernel" "$base" --ro-bind "$p/source/$file" "$k/kernel-src/$file" \
    --chdir "$PWD" bash ota/f14/kernel.sh
cmp "$p/live.config" "$p/ab-kernel/.config"
cmp "$base/include/generated/utsrelease.h" "$p/ab-kernel/include/generated/utsrelease.h"
grep -aq 'k7_early_waterline' "$p/ab-kernel/arch/arm64/boot/Image"
echo VERIFIED
