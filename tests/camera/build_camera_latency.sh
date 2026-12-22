#!/bin/bash
# Run from the Ubuntu project root. The board has libbpf but no compiler or BTF.
set -eu
mkdir -p build/a2
host=$PWD/build/bsp-sdk/rootfs-media-out/host
sys=$host/aarch64-buildroot-linux-gnu/sysroot
clang-14 -O2 -g -target bpf -I"$sys/usr/include" -c tests/system/camera_latency.bpf.c -o build/a2/camera_latency.bpf.o
"$host/bin/aarch64-none-linux-gnu-gcc" -O2 -Wall -Werror tests/camera/camera_latency.c -lbpf -lelf -lz -o build/a2/camera_latency
build/bsp-sdk/rootfs-display-out/host/bin/patchelf --set-interpreter /opt/k7-compat/lib/ld-linux-aarch64.so.1 --force-rpath --set-rpath /opt/rk3576/tools/perf/lib:/opt/k7-compat/lib build/a2/camera_latency
