SUMMARY = "K7 A/B FIT selector and RK3576 firmware"
LICENSE = "CLOSED"
inherit deploy
DEPENDS += "bison-native flex-native bc-native openssl-native"
FILESEXTRAPATHS:prepend := "${G5_INPUTS}:${THISDIR}/../../recipes-core/k7-ota/files:"
SRC_URI = "file://uboot.tar.gz file://rkbin.tar.gz file://k7.config file://selector.inc file://state.h"
S = "${WORKDIR}/u-boot"
PACKAGE_ARCH = "${MACHINE_ARCH}"
do_configure() {
    export HOSTCC=gcc HOSTCXX=g++
    unset CFLAGS CPPFLAGS CXXFLAGS LDFLAGS
    sed -i "s/^JOB=.*/JOB=4/" make.sh
    oe_runmake HOSTCC=gcc CROSS_COMPILE=${TARGET_PREFIX} distclean
    cp ${WORKDIR}/k7.config .config
    sed -i "s/u8 dbl, hdmi_len, video_len/u8 dbl, hdmi_len = 0, video_len/" common/edid.c
    sed -i "s/^int cmd_process(/enum command_ret_t cmd_process(/" include/command.h
    sed -i "s| -print-libgcc-file-name| --sysroot=${RECIPE_SYSROOT} -print-libgcc-file-name|" Makefile
    cp ${WORKDIR}/state.h arch/arm/mach-rockchip/k7-state.h
    if ! grep -q "static char .k7_fit_name" arch/arm/mach-rockchip/fit.c; then
    sed -e "/DECLARE_GLOBAL_DATA_PTR;/r ${WORKDIR}/selector.inc" -e '/part_name = PART_RECOVERY;/a\ else\n  part_name = k7_fit_name(dev_desc);' arch/arm/mach-rockchip/fit.c >fit.new
    mv fit.new arch/arm/mach-rockchip/fit.c
    fi
    test "$(grep -c "static char .k7_fit_name" arch/arm/mach-rockchip/fit.c)" = 1
    sed -i "s/python2/python3/g" make.sh arch/arm/mach-rockchip/decode_bl31.py arch/arm/mach-rockchip/make_fit_atf.py
    oe_runmake HOSTCC=gcc CROSS_COMPILE=${TARGET_PREFIX} olddefconfig
}
do_compile() {
    export HOSTCC=gcc HOSTCXX=g++
    unset CFLAGS CPPFLAGS CXXFLAGS LDFLAGS
    sed -i "s/^JOB=.*/JOB=4/" make.sh
    ./make.sh CROSS_COMPILE=$(command -v ${TARGET_PREFIX}gcc | sed 's/gcc$//')
    grep -aq 'K7-G6 FIT' u-boot
    test "$(stat -c%s uboot.img)" = 4194304
}
do_deploy() {
    install -m644 uboot.img ${DEPLOYDIR}/
    install -m644 rk3576_spl_loader*.bin rk3576_idblock*.img ${DEPLOYDIR}/
}
addtask deploy after do_compile before do_build
