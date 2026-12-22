K7_VERSION = "1.14.6"
IMAGE_INSTALL:append = " k7-perf"
ROOTFS_POSTPROCESS_COMMAND += "k7_g5; "
k7_g5() {
    r=${IMAGE_ROOTFS}
    s=$r/usr/share/k7-product
    sys=$r/etc/systemd/system
    b=$r/opt/rk3576/bin
    # Keep authorized operator public keys per device. No password assigned.
    sed -i 's/^root:!:/root:*:/;s/^jky:!:/jky:*:/' "$r/etc/shadow"
    printf '%s\n' 'AuthorizedKeysFile .ssh/authorized_keys /data/k7-access/%u' > "$r/etc/ssh/sshd_config.d/11-device-access.conf"
    # Match the panel's DMA handshake to the sensor and capture service.
    sed -i 's/--camera-profile 4k60/--camera-profile 1080p60/g' "$b/k7-panel.sh"
    sed -i 's/RKROBOT_UPLINK_SIZE=2160p/RKROBOT_UPLINK_SIZE=1080p/g' "$sys/rk3576-panel.service"
    grep -q -- '--camera-profile 1080p60' "$b/k7-panel.sh" || bbfatal "panel profile"
    grep -q 'RKROBOT_UPLINK_SIZE=1080p' "$sys/rk3576-panel.service" || bbfatal "panel uplink"
    install -m755 "$s/start.sh" "$b/f12-panel.sh"
    install -m755 "$s/proxy" "$b/k7-private-udp"
    install -m644 "$s/main.conf" "$sys/rk3576-camera-monitor.service.d/zz-fhd.conf"
    install -m644 "$s/sub.conf" "$sys/rk3576-camera-substreams.service.d/zz-fhd.conf"
    for n in rk3576-srt-control rk3576-srt-link rk3576-srt-direct rk3576-signal; do
        install -m644 "$s/$n" "$sys/$n.service"
    done
    install -m644 "$s/tail" "$sys/k7-tail.service"
    install -m644 "$s/udp" "$sys/k7-srt-udp@.service"
    for n in api job boot download transaction; do
        install -m755 "$s/$n" "$r/usr/sbin/k7-app-$n"
    done
    install -m644 "$s"/k7-* "$sys/"
    for u in k7-app.socket k7-app-report.service; do
        ln -sfn "../$u" "$sys/multi-user.target.wants/$u"
    done
    echo ${K7_VERSION} >"$r/etc/k7-version"
    echo ${K7_RELEASE_ID} >"$r/etc/k7-release-id"
    (cd "$r" && echo "K7-ABI2 tasks=2 recordings=3 model=yolo26-384-v1" && sha256sum etc/k7-media.env opt/k7-media/lib/librknnrt.so opt/rk3576/bin/dma_session opt/rk3576/bin/stream_service) >"$r/etc/k7-media.sha256" || bbfatal "ABI inputs"
    for f in dma_session video_ui monitor_service camera_substreams stream_service k7_signal tailscaled; do
        test -x "$b/$f" || bbfatal "missing $f"
    done
}
do_image_complete[depends] += "k7-fit:do_deploy k7-uboot:do_deploy k7-runtime:do_deploy"

