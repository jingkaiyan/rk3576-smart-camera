#!/usr/bin/env bash
set -euo pipefail

target=$1
project=$(cd "$(dirname "$0")/../.." && pwd)
modules="$project/build/bsp-sdk/artifacts/kernel/rootfs/lib/modules"
release=$(cat "$project/build/bsp-sdk/artifacts/kernel/kernelrelease")

mkdir -p "$target/lib/modules/$release"
rsync -a --exclude=build --exclude=source "$modules/$release/" "$target/lib/modules/$release/"
depmod -b "$target" "$release"
