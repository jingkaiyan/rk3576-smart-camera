#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../../build"
exec 8>storage-audit/trace.lock
flock 8
target=bsp-sdk/kernel-trace-src
if [[ -e $target ]]; then
    test -f "$target/tools/perf/Makefile" || exit 1
    exit 0
fi
sha256sum -c storage-audit/archive.sha256
tmp=$(mktemp -d bsp-sdk/.trace-rebuild.XXXXXX)
tar --zstd -xf storage-audit/trace.tar.zst -C "$tmp"
(cd "$tmp";sha256sum -c ../../storage-audit/trace.sha256)
mv -Tn "$tmp" "$target"
test ! -e "$tmp"
