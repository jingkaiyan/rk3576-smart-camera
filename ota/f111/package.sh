#!/bin/bash
set -euo pipefail
mkdir -p build/f111
sed -e 's/fhd9/f111/g;s/1\.11\.4/1.12.0/g;s/f111-5/f112-1/g;s/else "b"/else "a"/;s/linear-b\//linear-a-release\//g;s/hdr2-b\//hdr2-a\//;s/linear-b.img/linear-a.img/;s/hdr-b.img/hdr-a.img/;s/f111-b.raucb/f111-a.raucb/;s@s/1\\.10\\.0/1.12.0/g@s/1\\.10\\.0/1.12.0/g;s/-b\\./-a./g@' \
 -e '/^e2fsck/r ota/f111/include.sh' bsp/yocto/fhd60/release/package.sh >build/f111/build.sh
bash build/f111/build.sh
