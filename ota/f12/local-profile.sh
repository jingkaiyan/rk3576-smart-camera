#!/bin/sh
# F12 board only. Same E2 managed panel, no publish endpoint or microphone.
set -eu
case "$root" in ""|/run/f12-inactive) ;; *) exit 1;; esac
grep -Eq "^e2-f12-[ab]$" "$root/etc/k7-release-id"
test -b /dev/k7-control
dir=$root/etc/systemd/system/rk3576-camera-monitor.service.d
mkdir -p "$dir"
sed -e 's|publish --endpoint-file /data/device/publish.url|feed|' -e 's/ --microphone / /' "$root"/opt/rk3576/bin/k7-camera-start.sh >"$root"/opt/rk3576/bin/f12-panel.sh.new
grep -q 'stream_service" feed' "$root"/opt/rk3576/bin/f12-panel.sh.new
grep -q -- '--fps 60' "$root"/opt/rk3576/bin/f12-panel.sh.new
! grep -Eq 'publish|microphone' "$root"/opt/rk3576/bin/f12-panel.sh.new || exit 1
mv "$root"/opt/rk3576/bin/f12-panel.sh.new "$root"/opt/rk3576/bin/f12-panel.sh
cat >"$dir/99-f12-local.conf" <<'UNIT'
[Unit]
ConditionPathExists=
ConditionPathExists=/dev/k7-control
[Service]
ExecStart=
ExecStart=/bin/sh /opt/rk3576/bin/f12-panel.sh
UNIT
startup=$root/etc/systemd/system/rk3576-camera-startup.service.d
mkdir -p "$startup"
cat >"$startup/99-f12-local.conf" <<'UNIT'
[Service]
ExecStart=
ExecStart=/bin/sh -c 'if grep -q "mode=linear " /data/boot/selection-last; then exec systemctl start --no-block rk3576-camera-monitor; else exec /usr/bin/rk3576-camera-profile start; fi'
UNIT
for name in k7-iq-select k7-camera-boot-diagnostics; do
  dest=$root/opt/rk3576/bin/$name
  sh -n "/run/f12-tools/$name"
  cp "/run/f12-tools/$name" "$dest.new"
  chmod 755 "$dest.new"
  mv "$dest.new" "$dest"
done
