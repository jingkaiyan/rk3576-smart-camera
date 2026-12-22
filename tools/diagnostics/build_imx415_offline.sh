#!/usr/bin/env bash
set -euo pipefail
if [[ $# -ne 3 ]]; then
    echo "Usage: $0 KERNEL_DIR TOOLCHAIN_PREFIX OUTPUT_DIR" >&2
    exit 2
fi
kernel_dir=$(realpath "$1")
cross_prefix=$(realpath -m "$2")
output_dir=$(realpath -m "$3")
test -x "${cross_prefix}gcc"
mkdir -p "$output_dir"
make -C "$kernel_dir" O="$output_dir" ARCH=arm64 CROSS_COMPILE="$cross_prefix" \
    rockchip_linux_defconfig rk3576.config
make -C "$kernel_dir" O="$output_dir" ARCH=arm64 CROSS_COMPILE="$cross_prefix" -j4 \
    drivers/media/i2c/imx415.o
echo "Built IMX415 AArch64 object only. No image installed or flashed."
