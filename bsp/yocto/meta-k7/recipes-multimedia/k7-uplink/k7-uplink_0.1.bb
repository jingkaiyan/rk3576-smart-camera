SUMMARY = "Persistent camera startup profiles and autonomous SRT uplink"
LICENSE = "CLOSED"
SRC_URI = "file://rk3576-camera-profile file://rk3576-camera-mode file://rk3576-camera-uplink.service file://rk3576-camera-startup.service file://rk3576-camera-monitor.service"
S = "${WORKDIR}"
inherit systemd
RDEPENDS:${PN} = "k7-runtime util-linux-flock"
SYSTEMD_SERVICE:${PN} = "rk3576-camera-startup.service"
SYSTEMD_AUTO_ENABLE = "enable"
do_install() {
    install -d ${D}${bindir} ${D}${systemd_system_unitdir}
    install -m 0755 ${WORKDIR}/rk3576-camera-mode ${D}${bindir}/
    install -m 0755 ${WORKDIR}/rk3576-camera-profile ${D}${bindir}/
    install -m 0644 ${WORKDIR}/rk3576-camera-uplink.service ${D}${systemd_system_unitdir}/
    install -m 0644 ${WORKDIR}/rk3576-camera-startup.service ${D}${systemd_system_unitdir}/
    install -m 0644 ${WORKDIR}/rk3576-camera-monitor.service ${D}${systemd_system_unitdir}/
}
FILES:${PN} += "${systemd_system_unitdir}"
