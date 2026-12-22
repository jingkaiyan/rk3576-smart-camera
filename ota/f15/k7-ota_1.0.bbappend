SRC_URI += "file://k7-enroll file://k7-trust file://k7-version-check file://identity.pem file://policy.pub file://initial"
RDEPENDS:${PN} += "openssl-bin"
do_install:append() {
    install -m 0755 k7-enroll k7-trust k7-version-check ${D}${sbindir}/
    install -d ${D}/etc/rauc/initial
    install -m 0644 identity.pem policy.pub ${D}/etc/rauc/
    install -m 0644 initial/ring.* ${D}/etc/rauc/initial/
    echo 1.5.0 >${D}/etc/k7-version
}
