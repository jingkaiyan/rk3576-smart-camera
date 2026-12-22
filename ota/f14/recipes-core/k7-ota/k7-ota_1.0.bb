SUMMARY = "K7 F13 boot control and offline RAUC installer"
LICENSE = "CLOSED"
SRC_URI = "file://bootctl.c file://state.h file://k7-backend file://k7-install file://k7-check file://k7-trial.timer file://k7-trial.service file://watchdog.conf file://k7-iq-select file://k7-camera-boot-diagnostics"
S = "${WORKDIR}"
RDEPENDS:${PN} = "rauc rauc-conf"
do_compile() {
    ${CC} ${CFLAGS} bootctl.c -o k7-bootctl ${LDFLAGS}
}
do_install() {
    install -d ${D}${sbindir} ${D}/etc/systemd/system/timers.target.wants ${D}/etc/systemd/system.conf.d ${D}/usr/share/k7-ota
    install -m 0755 k7-bootctl k7-install k7-backend ${D}${sbindir}/
    for phase in pre post; do
        install -m 0755 k7-check ${D}${sbindir}/k7-$phase
    done
    install -m 0644 k7-trial.* ${D}/etc/systemd/system/
    ln -s ../k7-trial.timer ${D}/etc/systemd/system/timers.target.wants/k7-trial.timer
    install -m 0644 watchdog.conf ${D}/etc/systemd/system.conf.d/80-k7.conf
    install -m 0755 k7-iq-select k7-camera-boot-diagnostics ${D}/usr/share/k7-ota/
}
FILES:${PN} += "/usr/share/k7-ota"
