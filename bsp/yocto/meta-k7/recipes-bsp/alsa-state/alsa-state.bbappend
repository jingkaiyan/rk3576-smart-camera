FILESEXTRAPATHS:prepend := "${THISDIR}/files:"
SRC_URI += "file://k7-asound.state"
PACKAGE_ARCH = "${MACHINE_ARCH}"
do_install:append() {
    install -m 0644 ${WORKDIR}/k7-asound.state ${D}${localstatedir}/lib/alsa/asound.state
}
