#!/bin/bash
# Run from Ubuntu project root. Reuse the F16 Yocto layer and vendor media ABI.
set -euo pipefail
d=$PWD/ota/f110
o=$PWD/build/f110
core=$o/layer/recipes-core
mkdir -p "$core/k7-resources/files" "$core/k7-ota/files" "$core/images"
(cd "$o"; python3 "$d/prepare.py")
cp "$d"/../f19/k7-resources_1.0.bb "$core/k7-resources/"
cp "$d"/../f19/{k7-resources,k7-resources.service,k7-bind.conf,deploy.sh} build/f19/k7-resource.pub "$core/k7-resources/files/"
cp "$o"/{bootctl.c,k7-probe} "$d"/{k7-health,k7-confirm,k7-confirm.service} "$core/k7-ota/files/"
sed 's/1\.6\.0/1.10.0/g' build/f16/layer/recipes-core/k7-ota/k7-ota_1.0.bbappend >"$core/k7-ota/k7-ota_1.0.bbappend"
cat >>"$core/k7-ota/k7-ota_1.0.bbappend" <<'END'
SRC_URI += "file://k7-health file://k7-confirm file://k7-confirm.service file://k7-probe"
do_install:append() {
    install -m 0755 k7-health k7-confirm ${D}${sbindir}/
    install -m 0755 k7-probe ${D}${sbindir}/
    install -d ${D}/etc/systemd/system/multi-user.target.wants
    install -m 0644 k7-confirm.service ${D}/etc/systemd/system/
    ln -s ../k7-confirm.service ${D}/etc/systemd/system/multi-user.target.wants/k7-confirm.service
}
# GStreamer is supplied by the K7 /opt media runtime, not a second distro copy.
INSANE_SKIP:${PN} += "file-rdeps"
END
sed s/f16-1/f110-1/ build/f16/layer/recipes-core/images/k7-camera-image.bbappend >"$core/images/k7-camera-image.bbappend"
echo 'IMAGE_INSTALL:append = " k7-download k7-resources"' >>"$core/images/k7-camera-image.bbappend"
