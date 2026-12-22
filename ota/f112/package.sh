#!/bin/bash
set -euo pipefail
mkdir -p build/f112
sed -e 's/fhd9/f112/g;s/1\.11\.4/1.12.1/g;s/f111-5/f112-2/g' -e '/^e2fsck/r ota/f111/include.sh' bsp/yocto/fhd60/release/package.sh >build/f112/build.sh
bash build/f112/build.sh
