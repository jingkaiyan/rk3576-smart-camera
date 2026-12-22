#!/bin/bash
# From the Ubuntu project root. No camera frames, SSH private keys or /data.
set -euo pipefail
umask 077
base=build/e2
python3 bsp/yocto/e2-verify-build.py "$base"
cd "$base"
dest=e2-inputs.tar
tar --sort=name --owner=0 --group=0 --mtime=@1700000000 -cf "$dest.new" \
    --transform='s,^e2-conf/,build/conf/,' \
    --transform='s,^k7-\(media\|source\).tar.gz$,meta-k7/recipes-multimedia/k7-runtime/files/&,' \
    k7-media.tar.gz k7-source.tar.gz -C ../../bsp/yocto meta-k7 e2-build.sh e2-rebuild.sh e2-conf/local.conf e2-conf/bblayers.conf
tar tf "$dest.new" >bundle.list
for f in build/conf/local.conf build/conf/bblayers.conf meta-k7/recipes-multimedia/k7-runtime/files/k7-media.tar.gz meta-k7/recipes-multimedia/k7-runtime/files/k7-source.tar.gz; do
    grep -Fxq "$f" bundle.list
done
mv "$dest.new" "$dest"
sha256sum "$dest" >bundle.sha256
