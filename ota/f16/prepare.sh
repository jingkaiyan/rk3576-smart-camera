#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
o=../../build/f16
dest=$o/layer/recipes-core
mkdir -p "$dest/k7-ota/files" "$dest/images"
cp k7-release "$o"/{tls.pem,manifest.pub} "$dest/k7-ota/files/"
sed s/1.5.0/1.6.0/ ../f15/k7-ota_1.0.bbappend >"$dest/k7-ota/k7-ota_1.0.bbappend"
cat >>"$dest/k7-ota/k7-ota_1.0.bbappend" <<'APPEND'
SRC_URI += "file://k7-release file://tls.pem file://manifest.pub"
RDEPENDS:${PN} += "curl"
do_install:append() {
    install -d ${D}/etc/k7-release
    install -m 0644 tls.pem manifest.pub ${D}/etc/k7-release/
    install -m 0755 k7-release ${D}${sbindir}/
}
APPEND
sed s/f15-1/f16-1/ ../../build/f15/layer/recipes-core/images/k7-camera-image.bbappend >"$dest/images/k7-camera-image.bbappend"
