#!/bin/bash
set -euo pipefail
d=ota/f110
o=build/f110
mkdir -p "$o"
sdk=$PWD/build/bsp-sdk/rootfs-display-out
sys=$sdk/staging/usr
cc=$sdk/host/bin/aarch64-none-linux-gnu
"$cc-g++" -O2 -Wall -Wextra -Werror -std=c++17 -I. -Isrc/encoder -I"$sys/include/gstreamer-1.0" \
 -I"$sys/include/glib-2.0" -I"$sys/lib/glib-2.0/include" "$d/probe.cpp" src/encoder/encoded_pool.cpp \
 -lgstapp-1.0 -lgstreamer-1.0 -lgobject-2.0 -lglib-2.0 -lasound -pthread \
 -Wl,-z,relro,-z,now -o "$o/k7-probe"

