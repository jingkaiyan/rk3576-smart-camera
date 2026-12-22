#!/bin/bash
set -euo pipefail
sdk=build/bsp-sdk/rootfs-display-out
out=build/f17
"$sdk/host/bin/aarch64-none-linux-gnu-gcc" -O2 -Wall -Wextra -Werror -I"$out/usr/include" -I"$sdk/staging/usr/include" \
 ota/f17/fetch.c -o "$out/k7-fetch" build/f16/tools/usr/lib/libcurl.so.4 \
 -L"$sdk/staging/usr/lib" -lcrypto -Wl,--allow-shlib-undefined,-z,relro,-z,now
