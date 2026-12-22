#!/usr/bin/env bash
set -euo pipefail

project=$(cd "$(dirname "$0")/../.." && pwd)
build="$project/build/bsp-sdk"
source_dir="$build/vendor/u-boot"
artifact_dir="$build/artifacts/uboot"
cross="$project/build/imx415-sdk-build/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu/bin/aarch64-none-linux-gnu-"

cp "$project/bsp/uboot/config/kickpi-k7_defconfig" "$source_dir/configs/kickpi-k7_defconfig"
cd "$source_dir"
./make.sh kickpi-k7 CROSS_COMPILE="$cross" --spl
mkdir -p "$artifact_dir"
cp uboot.img rk3576_spl_loader_v1.09.108.bin rk3576_idblock_v1.09.108.img "$artifact_dir/"
cp .config "$artifact_dir/uboot.config"
cp ../rkbin/RKBOOT/RK3576MINIALL.ini ../rkbin/RKTRUST/RK3576TRUST.ini "$artifact_dir/"
sha256sum "$artifact_dir/uboot.img" "$artifact_dir/"*.bin "$artifact_dir/"*.ini \
    > "$artifact_dir/SHA256SUMS"
