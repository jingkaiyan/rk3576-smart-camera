SUMMARY = "K7 network and public-key login configuration"
LICENSE = "CLOSED"
SRC_URI = "file://authorized_keys file://k7-system-slot"
S = "${WORKDIR}"
inherit allarch useradd
USERADD_PACKAGES = "${PN}"
GROUPADD_PARAM:${PN} = "-g 1000 jky"
USERADD_PARAM:${PN} = "-u 1000 -g jky -G wheel -m -s /bin/bash jky"
RDEPENDS:${PN} += "sudo bash"

do_install() {
    install -d ${D}${sbindir}
    install -m 0755 ${WORKDIR}/k7-system-slot ${D}${sbindir}/k7-system-slot
    install -d -m 0700 ${D}${ROOT_HOME}/.ssh
    install -m 0600 ${WORKDIR}/authorized_keys ${D}${ROOT_HOME}/.ssh/authorized_keys
    install -d -o 1000 -g 1000 -m 0700 ${D}/home/jky/.ssh
    install -o 1000 -g 1000 -m 0600 ${WORKDIR}/authorized_keys ${D}/home/jky/.ssh/authorized_keys
    install -d ${D}${sysconfdir}/sudoers.d
    printf '%%wheel ALL=(ALL:ALL) ALL\n' > ${D}${sysconfdir}/sudoers.d/20-k7-wheel
    chmod 0440 ${D}${sysconfdir}/sudoers.d/20-k7-wheel
    install -d ${D}${sysconfdir}/systemd/network
    printf '[Match]\nName=eth* en*\n\n[Network]\nDHCP=yes\n' > ${D}${sysconfdir}/systemd/network/20-wired.network
    install -d ${D}${sysconfdir}/ssh/sshd_config.d
    printf 'Match User jky\n    PasswordAuthentication yes\n' > ${D}${sysconfdir}/ssh/sshd_config.d/30-jky.conf
    printf 'PermitRootLogin prohibit-password\nPasswordAuthentication no\n' > ${D}${sysconfdir}/ssh/sshd_config.d/20-k7.conf
}
FILES:${PN} = "${ROOT_HOME}/.ssh /home/jky /etc ${sbindir}/k7-system-slot"
CONFFILES:${PN} = "${ROOT_HOME}/.ssh/authorized_keys /etc/systemd/network/20-wired.network"

# Both Ethernet ports are DHCP-capable. An unplugged port must not block the other.
do_install:append() {
    install -d ${D}${sysconfdir}/systemd/system/systemd-networkd-wait-online.service.d
    printf '[Service]\nExecStart=\nExecStart=${systemd_unitdir}/systemd-networkd-wait-online --any --ipv4\n' > ${D}${sysconfdir}/systemd/system/systemd-networkd-wait-online.service.d/20-k7.conf
}
