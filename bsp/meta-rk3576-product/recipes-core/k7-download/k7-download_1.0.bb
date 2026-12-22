SUMMARY = "K7 authenticated resumable OTA staging"
LICENSE = "CLOSED"
SRC_URI = "file://fetch.c file://k7-download"
S = "${WORKDIR}"
DEPENDS = "curl openssl"
RDEPENDS:${PN} = "k7-ota curl openssl-bin"
do_compile() {
    ${CC} ${CFLAGS} fetch.c -o k7-fetch ${LDFLAGS} -lcurl -lcrypto
}
do_install() {
    install -d ${D}${sbindir}
    install -m 0755 k7-download k7-fetch ${D}${sbindir}/
}
