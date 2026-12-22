# Spare card profile. Keep the F12 local-only monitor and no network credentials.
IMAGE_INSTALL:append = " k7-ota"
ROOTFS_POSTPROCESS_COMMAND += "k7_f14_spare; "
k7_f14_spare() {
    r=${IMAGE_ROOTFS}
    rm -f "$r/usr/sbin/k7-system-slot" "$r/opt/rk3576/bin/k7-camera-boot-mode"
    for u in k7-tail k7-srt-udp@34610 k7-srt-udp@34611 k7-srt-udp@34612 rk3576-signal rk3576-srt-control rk3576-srt-direct rk3576-srt-link; do
        rm -f "$r/etc/systemd/system/multi-user.target.wants/$u.service"
    done
    install -m 0755 "$r"/usr/share/k7-ota/k7-* "$r/opt/rk3576/bin/"
    d="$r/etc/systemd/system/rk3576-camera-substreams.service.d"
    mkdir -p "$d"
    printf '[Unit]\nConditionFileNotEmpty=/data/device/substream.key\n' >"$d/99-f14-key.conf"
    echo f14-1 >"$r/etc/k7-release-id"
    printf 'HostKey /data/k7-identity/ssh_host_ed25519_key\n' >"$r/etc/ssh/sshd_config.d/10-f14.conf"
    printf '/dev/k7-active / ext4 defaults 0 0\nproc /proc proc defaults 0 0\ndevpts /dev/pts devpts mode=0620,ptmxmode=0666,gid=5 0 0\ntmpfs /tmp tmpfs defaults,nosuid,nodev 0 0\n' >"$r/etc/fstab"
    sed -e 's|publish --endpoint-file /data/device/publish.url|feed|' -e 's/ --microphone / /' "$r/opt/rk3576/bin/k7-camera-start.sh" >"$r/opt/rk3576/bin/f12-panel.sh"
    d="$r/etc/systemd/system/rk3576-camera-monitor.service.d"
    printf '[Unit]\nConditionPathExists=\nConditionPathExists=/dev/k7-control\n[Service]\nExecStart=\nExecStart=/bin/sh /opt/rk3576/bin/f12-panel.sh\n' >"$d/99-f12-local.conf"
    d="$r/etc/systemd/system/rk3576-camera-startup.service.d"
    mkdir -p "$d"
    printf '%s\n' '[Service]' 'ExecStart=' "ExecStart=/bin/sh -c 'if grep -q \"mode=linear \" /data/boot/selection-last; then exec systemctl start --no-block rk3576-camera-monitor; else exec /usr/bin/rk3576-camera-profile start; fi'" >"$d/99-f12-local.conf"
}
