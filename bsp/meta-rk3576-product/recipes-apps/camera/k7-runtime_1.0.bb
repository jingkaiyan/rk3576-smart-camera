SUMMARY = "K7 E2 board media bundle using the Yocto dynamic loader"
DESCRIPTION = "Pinned RK BSP plugins, device programs and service units. Target glibc and libstdc++ are supplied by Yocto."
LICENSE = "CLOSED"
SRC_URI = "file://runtime.tar.gz;subdir=runtime file://abi.tar.gz;subdir=app file://Makefile;subdir=app file://probe.cpp;subdir=app file://model.rknn file://camera.tar.gz;subdir=app file://k7-camera-mode@.service file://k7-iq-select.service"
SRC_URI += "file://g3-cluster.conf"
S = "${WORKDIR}/runtime"
inherit systemd
SYSTEMD_SERVICE:${PN} = "rkaiq_3A.service"
SYSTEMD_AUTO_ENABLE = "enable"
COMPATIBLE_MACHINE = "kickpi-k7"
PACKAGE_ARCH = "${MACHINE_ARCH}"
RDEPENDS:${PN} = "libstdc++ libgcc libatomic libgomp bash alsa-utils-alsactl alsa-utils-aplay"
# This explicitly versioned vendor package is not a shared-library provider.
EXCLUDE_FROM_SHLIBS = "1"
SKIP_FILEDEPS:${PN} = "1"
INHIBIT_PACKAGE_STRIP = "1"
INHIBIT_PACKAGE_DEBUG_SPLIT = "1"
INSANE_SKIP:${PN} = "already-stripped ldflags dev-so"
K7_APPS = "k7_pair dma_session video_ui stream_service monitor_service display_setup camera_substreams srt_control srt_link srt_direct srt_udp_proxy k7_signal resource_status dma_capture_service rkcam-memstat rkcam-trace"
do_compile() {
    # Source tarballs have a fixed epoch. Rebuild even if previous objects are newer.
    oe_runmake -B -C ${WORKDIR}/app MEDIA=${S}/opt/k7-media/lib
}
do_install() {
    install -d ${D}
    cp -R --no-preserve=ownership ${S}/opt ${S}/etc ${S}/usr ${D}/
    # Owned by k7-perf, never ship duplicate private libraries.
    rm -rf ${D}/opt/rk3576/tools/perf
    rm -f ${D}/opt/rk3576/bin/perf ${D}${bindir}/perf
    install -d ${D}${bindir}
    for cmd in rkcam-memstat rkcam-trace resource_status tailscale; do
        ln -s /opt/rk3576/bin/$cmd ${D}${bindir}/$cmd
    done
    install -D -m 0644 ${WORKDIR}/g3-cluster.conf ${D}${sysconfdir}/systemd/system/rk3576-camera-substreams.service.d/zzzy-g3f.conf
    for exe in ${K7_APPS}; do
        install -m 0755 ${WORKDIR}/app/$exe ${D}/opt/rk3576/bin/
    done
    install -m 0644 ${WORKDIR}/k7-*.service ${D}${systemd_system_unitdir}/
    ln -sfn ../../../k7-media/lib/gstreamer-1.0/libgstrockchipmpp.so ${D}/opt/rk3576/lib/gstreamer-1.0/libgstrockchipmpp.so
    for f in ${D}/opt/k7-media/etc/fonts/conf.d/*.conf; do
        if [ -L "$f" ]; then
            ln -sfn ../../../usr/share/fontconfig/conf.avail/$(basename "$f") "$f"
        fi
    done
    test ! -e ${D}/opt/k7-compat
    test -x ${D}/opt/rk3576/bin/monitor_service
    test -f ${D}/etc/systemd/system/rk3576-panel.service
    test -f ${D}/opt/rk3576/lib/gstreamer-1.0/libgstrockchipmpp.so
    install -D -m0644 ${WORKDIR}/model.rknn ${D}/opt/rk3576/models/yolo26n-rk3576-mixed-384-head/model.rknn
    install -D -m0755 ${WORKDIR}/app/k7-probe ${D}${sbindir}/k7-probe
}
FILES:${PN} = "/opt /etc /usr"
FILESEXTRAPATHS:prepend := "${G5_INPUTS}:"
SRC_URI += "file://qt-host.tar.gz;subdir=app"
G5_FILES = "start.sh proxy main.conf sub.conf rk3576-srt-control rk3576-srt-link rk3576-srt-direct rk3576-signal tail udp api job boot download transaction k7-app.socket k7-app@.service k7-app-job.service k7-app-report.service k7-aux.service"
SRC_URI += "${@' '.join('file://'+x+';subdir=product' for x in d.getVar('G5_FILES').split())}"
do_install:append() {
    install -d ${D}/usr/share/k7-product
    install -m644 ${WORKDIR}/product/* ${D}/usr/share/k7-product/
}
require sdk.inc
