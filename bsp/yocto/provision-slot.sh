#!/bin/sh
# Apply only this board's identity to an already-mounted native Yocto slot.
set -eu
root=$1
identity=$2
slot=$3
case "$slot" in a) device=PARTUUID=c57a3576-1116-4b53-8000-1d28000054a9;; b) device=PARTUUID=8df6d2a5-93ad-5ccb-a32b-b489dc8420d7;; r) device=PARTUUID=18f433e6-2094-59bb-9001-8d13fefe1470;; *) exit 2;; esac
if grep -q '^kickpi:' "$root/etc/passwd"; then
    chroot "$root" /usr/sbin/usermod -l jky -d /home/jky -m kickpi
    chroot "$root" /usr/sbin/groupmod -n jky kickpi
fi
printf 'jky:%s\n' "${K7_USER_PASSWORD:?set K7_USER_PASSWORD locally}" | chroot "$root" /usr/sbin/chpasswd
mkdir -p "$root/etc/ssh/sshd_config.d"
printf 'Match User jky\n    PasswordAuthentication yes\n' >"$root/etc/ssh/sshd_config.d/30-jky.conf"
grep -q '^ID=k7$' "$root/etc/os-release"
mkdir -p "$root/root/.ssh" "$root/usr/libexec" "$root/data" "$root/etc/systemd/system/timers.target.wants"
cp "$identity/authorized_keys" "$root/root/.ssh/authorized_keys"
chmod 700 "$root/root/.ssh"
chmod 600 "$root/root/.ssh/authorized_keys"
cp "$identity/ssh_host_ed25519_key" "$root/etc/ssh/"
cp "$identity/ssh_host_ed25519_key.pub" "$root/etc/ssh/"
chmod 600 "$root/etc/ssh/ssh_host_ed25519_key"
cp "$identity/machine-id" "$root/etc/machine-id"
echo "$slot" >"$root/etc/k7-slot"
# initramfs has already mounted the selected root and data; no duplicate fsck.
printf '%s / ext4 defaults 0 0\nproc /proc proc defaults 0 0\ndevpts /dev/pts devpts mode=0620,ptmxmode=0666,gid=5 0 0\ntmpfs /tmp tmpfs defaults,nosuid,nodev 0 0\n' "$device" >"$root/etc/fstab"
cat >"$root/usr/libexec/k7-trial-check" <<'EOF'
#!/bin/sh
[ -f /data/boot/state ] || exit 0
read mode slot previous </data/boot/state
[ "$mode" != booting ] || systemctl reboot
EOF
chmod 755 "$root/usr/libexec/k7-trial-check"
cat >"$root/etc/systemd/system/k7-yocto-trial.service" <<'EOF'
[Unit]
Description=Roll back an unconfirmed system slot
[Service]
Type=oneshot
ExecStart=/usr/libexec/k7-trial-check
EOF
cat >"$root/etc/systemd/system/k7-yocto-trial.timer" <<'EOF'
[Unit]
Description=Five-minute system slot confirmation deadline
[Timer]
OnBootSec=300
Unit=k7-yocto-trial.service
[Install]
WantedBy=timers.target
EOF
ln -sfn ../k7-yocto-trial.timer "$root/etc/systemd/system/timers.target.wants/k7-yocto-trial.timer"
rmdir "$root/mnt/previous-system" 2>/dev/null || true
if [ -f /recovery/tools/rkmon ]; then
    cp /recovery/tools/rkmon "$root/usr/bin/rkmon"
    mkdir -p "$root/usr/share/licenses/rkmon"
    cp /recovery/tools/LICENSE "$root/usr/share/licenses/rkmon/LICENSE"
fi
if [ "$slot" != r ] && [ -f /recovery/tools/video_ui ]; then
    cp /recovery/tools/video_ui "$root/opt/rk3576/bin/video_ui"
fi
if [ "$slot" != r ] && [ -d /recovery/tools/camera-profile ]; then
    for name in rk3576-camera-mode rk3576-camera-profile; do
        cp "/recovery/tools/camera-profile/$name" "$root/usr/bin/"
    done
    for name in rk3576-camera-uplink.service rk3576-camera-startup.service rk3576-camera-monitor.service; do
        cp "/recovery/tools/camera-profile/$name" "$root/usr/lib/systemd/system/"
    done
    mkdir -p "$root/etc/systemd/system/multi-user.target.wants"
    rm -f "$root/etc/systemd/system/multi-user.target.wants/rk3576-display.service"
    ln -sfn /usr/lib/systemd/system/rk3576-camera-startup.service "$root/etc/systemd/system/multi-user.target.wants/rk3576-camera-startup.service"
fi

sync
