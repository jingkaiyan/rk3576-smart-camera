SUMMARY = "K7 signed application and RKNN generations"
LICENSE = "CLOSED"
SRC_URI = "file://k7-resources file://deploy.sh file://k7-bind.conf file://k7-resources.service file://k7-resource.pub"
S = "${WORKDIR}"
RDEPENDS:${PN} = "k7-ota openssl-bin systemd"
do_install() {
    sh deploy.sh "${D}" "${systemd_system_unitdir}"
}
FILES:${PN} += "${systemd_system_unitdir}"
