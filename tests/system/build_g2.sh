#!/bin/sh
# From project root after building the ARM64 application targets.
set -eu
out=build/g2/kit
mkdir -p "$out"
host=$PWD/build/bsp-sdk/rootfs-media-out/host
sys=$host/aarch64-buildroot-linux-gnu/sysroot
clang-14 -O2 -g -target bpf -I"$sys/usr/include" -c tests/system/camera_latency.bpf.c -o "$out/camera_latency.bpf.o"
"$host/bin/aarch64-none-linux-gnu-gcc" -O2 -Wall -Werror tests/camera/camera_latency.c \
    -Wl,-Bstatic -lbpf -lelf -lz -Wl,-Bdynamic -o "$out/camera_latency"
cp build/bsp-display-app/rkcam-memstat build/bsp-display-app/rkcam-trace bsp/platform/rkcam-g2.sh bsp/platform/capture-camera-trace.sh "$out/"
(cd "$out" && sha256sum rkcam-memstat rkcam-trace camera_latency camera_latency.bpf.o *.sh > SHA256SUMS)

# Opt-in local fixtures. They are not part of the firmware or default probes.
if test "${K7_BUILD_FIXTURES:-0}" = 1; then
    cc=build/bsp-sdk/rootfs-display-out/host/bin/aarch64-none-linux-gnu-gcc
    sdk=$("$cc" -print-sysroot)
    mkdir -p "$out/fixtures"
    "$cc" -O2 -Wall -Werror tests/system/g2_storage.c -o "$out/fixtures/io"
    "$cc" -O2 -Wall -Werror tests/system/g2_loopback.c -o "$out/fixtures/loss"
    "$cc" -O2 -Wall -Werror tests/system/g2_silent_pull.c -I"$sdk/usr/include/gstreamer-1.0" \
        -I"$sdk/usr/include/glib-2.0" -I"$sdk/usr/lib/glib-2.0/include" \
        -lgstreamer-1.0 -lglib-2.0 -lgobject-2.0 -o "$out/fixtures/pull"
    (cd "$out/fixtures" && sha256sum io loss pull > SHA256SUMS)
fi
