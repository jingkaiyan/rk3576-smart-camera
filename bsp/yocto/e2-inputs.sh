#!/bin/sh
set -eu
cd /
tar cf - opt/k7-compat/etc/fonts opt/k7-compat/lib opt/k7-compat/qml opt/k7-compat/usr/share opt/rk3576/lib opt/rk3576/models opt/rk3576/config opt/rk3576/tools opt/rk3576/.app-release \
 opt/rk3576/bin/* usr/bin/k7-gst-plugin-scanner usr/bin/rkaiq_3A_server etc/iqfiles usr/lib/modules usr/lib/systemd/system/rkaiq_3A.service* usr/lib/systemd/system/rk3576-display.service* \
 etc/systemd/system/rk3576-*.service etc/systemd/system/k7-tail.service etc/systemd/system/k7-srt-udp@.service etc/systemd/system/rk3576-camera-monitor.service.d \
 etc/k7-media.env etc/profile.d/k7-media.sh
