SUMMARY = "K7 arm64 camera kernel and DTB"
LICENSE = "GPL-2.0-only"
LIC_FILES_CHKSUM = "file://COPYING;md5=1379a04c68890d1adb6869ea17899ff5"
inherit deploy
DEPENDS += "bc-native bison-native flex-native openssl-native elfutils-native"
FILESEXTRAPATHS:prepend := "${G5_INPUTS}:"
SRC_URI = "file://linux.tar.gz file://imx415.patch file://k7.config"
S = "${WORKDIR}/kernel-src"
B = "${WORKDIR}/out"
PACKAGE_ARCH = "${MACHINE_ARCH}"
EXTRA_OEMAKE = "-C ${S} O=${B} ARCH=arm64 CROSS_COMPILE=${TARGET_PREFIX} HOSTCC='${BUILD_CC}' KBUILD_BUILD_USER=k7 KBUILD_BUILD_HOST=yocto"
do_configure() {
    cp ${WORKDIR}/k7.config ${B}/.config
    oe_runmake olddefconfig
}
do_compile() {
    unset CFLAGS CPPFLAGS CXXFLAGS LDFLAGS
    oe_runmake Image rockchip/rk3576-kickpi-k7-linux.dtb
}
do_deploy() {
    install -m644 ${B}/arch/arm64/boot/Image ${B}/arch/arm64/boot/dts/rockchip/rk3576-kickpi-k7-linux.dtb ${DEPLOYDIR}/
}
addtask deploy after do_compile before do_build
