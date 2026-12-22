#!/bin/bash
# Run on Ubuntu from project root after verifying the lab rootfs digest.
set -euo pipefail
umask 077
o=build/f110
test ! -e "$o/release"
test "$(debugfs -R 'cat /etc/k7-release-id' "$o/rootfs.img" 2>/dev/null)" = f110-1
test "$(debugfs -R 'cat /etc/k7-version' "$o/rootfs.img" 2>/dev/null)" = 1.10.0
mkdir "$o/release"
cp build/f16/verify.conf "$o/"
cp -r build/f16/5 "$o/"
sed -e 's|build/f14|build/f110/release|g' -e 's/f14-1/f110-1/g' -e 's/else "ab"/else "b"/' ota/f14/fit.py |python3 -
ln "$o"/rootfs.img "$o"/release/rootfs.img
ln "$o"/release/linear-b/boot.img "$o"/release/linear-b.img
ln "$o"/release/hdr2-b/boot.img "$o"/release/hdr-b.img
sed -e 's/f16/f110/g;s/1\.6\.0/1.10.0/g' build/f16/signer.py >"$o/signer.py"
sed -e 's/f16/f110/g' -e 's|/dev/shm/k7-release\.[a-zA-Z0-9]*|/job/build/f110/release|' build/f16/serve.sh >"$o/serve.sh"
python3 "$o/signer.py" digest
