SRC_URI += "file://k7-enroll file://k7-trust file://k7-version-check file://identity.pem file://policy.pub file://initial"
RDEPENDS:${PN} += "openssl-bin"
do_install:append() {
    install -m 0755 k7-enroll k7-trust k7-version-check ${D}${sbindir}/
    install -d ${D}/etc/rauc/initial
    install -m 0644 identity.pem policy.pub ${D}/etc/rauc/
    install -m 0644 initial/ring.* ${D}/etc/rauc/initial/
    echo 1.10.0 >${D}/etc/k7-version
}
SRC_URI += "file://k7-release file://tls.pem file://manifest.pub"
RDEPENDS:${PN} += "curl"
do_install:append() {
    install -d ${D}/etc/k7-release
    install -m 0644 tls.pem manifest.pub ${D}/etc/k7-release/
    install -m 0755 k7-release ${D}${sbindir}/
}
SRC_URI += "file://k7-health file://k7-confirm file://k7-confirm.service"
do_install:append() {
    install -m 0755 k7-health k7-confirm ${D}${sbindir}/
    install -d ${D}/etc/systemd/system/multi-user.target.wants
    install -m 0644 k7-confirm.service ${D}/etc/systemd/system/
    ln -s ../k7-confirm.service ${D}/etc/systemd/system/multi-user.target.wants/k7-confirm.service
}
# GStreamer is supplied by the K7 /opt media runtime, not a second distro copy.
INSANE_SKIP:${PN} += "file-rdeps"
