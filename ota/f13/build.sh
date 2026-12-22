#!/bin/bash
set -euo pipefail
dir=$PWD/ota/f13
src=$PWD/build/bsp-sdk/vendor/u-boot
cd build/f12/u-boot
cp "$dir/state.h" arch/arm/mach-rockchip/k7-f13-state.h
sed -e "/DECLARE_GLOBAL_DATA_PTR;/r $dir/selector.inc" -e '/part_name = PART_RECOVERY;/a\	else\n		part_name = k7_fit_name(dev_desc);' "$src/arch/arm/mach-rockchip/fit.c" >arch/arm/mach-rockchip/fit.c
test -f ../../f13/p1-f12.img || cp uboot.img ../../f13/p1-f12.img
./make.sh CROSS_COMPILE="$(cat .cc)"
test "$(stat -c%s uboot.img)" = 4194304
strings u-boot |grep 'K7-F13 FIT'
cp uboot.img ../../f13/p1.img
