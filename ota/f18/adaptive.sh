#!/bin/bash
set -euo pipefail
umask 077
o=build/f18
stage=$(mktemp -d /dev/shm/k7-adapt.XXXXXX)
ln -s "$stage" "$o/release"
cp -r build/f16/{5,verify.conf} "$o/"
echo "f4a1c8a4d86c5d0c933408cca7c401e2e40f63f0b7b90e04367c59f7991d505e  build/f16/f16-b.raucb"|sha256sum -c -
unsquashfs -no-progress -processors 3 -f -d "$stage" build/f16/f16-b.raucb '*.img'
sed -e 's/f16/f18/g' -e '/^filename=.*img$/a adaptive=block-hash-index' build/f16/signer.py >"$o/signer.py"
sed -e 's/f16/f18/g' -e "s|/dev/shm/k7-release\.[a-zA-Z0-9]*|$stage|" build/f16/serve.sh >"$o/serve.sh"
digest=$(python3 "$o/signer.py" digest)
test "$digest" = 334894cf181a05769c014324b12edcd67cdc399237f6222be1f95983c17ccd06
bash "$o/serve.sh" "$digest" >"$o/sign.log" 2>&1 &
pid=$!
sleep 1
python3 "$o/signer.py" request "$digest"
wait "$pid"
