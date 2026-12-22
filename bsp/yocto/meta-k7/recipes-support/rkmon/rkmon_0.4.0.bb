SUMMARY = "Rockchip hardware monitor with RK3576 BSP adaptation"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://LICENSE;md5=037cff37d14a5242069158040ef54cd2"
PV = "0.4.0+rk3576.1"
SRC_URI = "file://rkmon-rk3576 file://LICENSE"
S = "${WORKDIR}"
COMPATIBLE_HOST = "aarch64.*-linux"
INSANE_SKIP:${PN} = "already-stripped ldflags"
INHIBIT_PACKAGE_STRIP = "1"
INHIBIT_PACKAGE_DEBUG_SPLIT = "1"
do_install() {
    install -d ${D}${bindir} ${D}${datadir}/licenses/rkmon
    install -m 0755 ${WORKDIR}/rkmon-rk3576 ${D}${bindir}/rkmon
    install -m 0644 ${WORKDIR}/LICENSE ${D}${datadir}/licenses/rkmon/LICENSE
}
FILES:${PN} += "${datadir}/licenses/rkmon"
