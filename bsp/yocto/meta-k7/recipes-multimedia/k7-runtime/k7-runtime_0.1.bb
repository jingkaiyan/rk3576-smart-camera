SUMMARY = "K7 E2 board media bundle using the Yocto dynamic loader"
DESCRIPTION = "Pinned RK BSP plugins, device programs and service units. Target glibc and libstdc++ are supplied by Yocto."
LICENSE = "CLOSED"
SRC_URI = "file://k7-media.tar.gz;subdir=runtime file://k7-media.sha256 file://k7-source.tar.gz;subdir=app file://k7-camera-mode@.service file://k7-iq-select.service"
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
K7_APPS = "dma_session video_ui stream_service monitor_service display_setup camera_substreams srt_control srt_link srt_direct srt_udp_proxy k7_signal resource_status dma_capture_service rkcam-memstat rkcam-trace"
do_compile() {
    oe_runmake -C ${WORKDIR}/app MEDIA=${S}/opt/k7-media/lib
}
do_install() {
    install -d ${D}
    cp -R --no-preserve=ownership ${S}/opt ${S}/etc ${S}/usr ${D}/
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
    install -m 0644 ${WORKDIR}/k7-media.sha256 ${D}/etc/k7-media.sha256
}
FILES:${PN} = "/opt /etc /usr"
python do_verify_bundle() {
    import hashlib, pathlib
    for line in (pathlib.Path(d.getVar("WORKDIR")) / "k7-media.sha256").read_text().splitlines():
        expected, name = line.split()
        archive = pathlib.Path(bb.fetch2.localpath("file://" + name, d))
        if hashlib.sha256(archive.read_bytes()).hexdigest() != expected:
            bb.fatal("K7 input changed: " + name)
}
addtask verify_bundle after do_unpack before do_patch
