#!/bin/bash
# project root. Keep large intermediate images in tmpfs.
set -euo pipefail
o=build/f16
test ! -e "$o/release"
stage=$(mktemp -d /dev/shm/k7-release.XXXXXX)
ln -s "$stage" "$o/release"
sed -e "s|build/f14|$stage|g" -e 's/f14-1/f16-1/g' -e 's/else "ab"/else "b"/' ota/f14/fit.py |python3 -
ln "$stage/linear-b/boot.img" "$stage/linear-b.img"
ln "$stage/hdr2-b/boot.img" "$stage/hdr-b.img"
cp build/f15/verify.conf "$o/"
mkdir -p "$o/5"
cp build/f15/5/ring.pem "$o/5/"
sed -e 's/f15/f16/g;s/1\.5\.0/1.6.0/g;s/-a\./-b./g;s|4/ring|5/ring|g' ota/f15/signer.py >"$o/signer.py"
sed -e 's|build/f15|build/f16|g;s|ota/f15/signer.py|build/f16/signer.py|g' ota/f15/serve.sh >"$o/serve.sh"
sed -i 's/k7-f16-lab/k7-f15-lab/g' "$o/signer.py"
sed -i "s|/job/build/f16/release|$stage|" "$o/serve.sh"
