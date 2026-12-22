#!/bin/sh
# Read-only inventory. Does not start camera, change frequencies, or touch boot.
set -u
date -Is
uname -a
printf '\n=== V4L2 topology ===\n'
v4l2-ctl --list-devices || true
for media in /dev/media*; do
  [ -e "$media" ] && media-ctl -d "$media" -p || true
done
printf '\n=== libraries / plugins ===\n'
for plugin in v4l2src mpph264enc h264parse rtph264pay appsink appsrc mp4mux kmssink glimagesink; do
  gst-inspect-1.0 "$plugin" || true
done
printf '\n=== services ===\n'
systemctl status rkaiq_3A --no-pager || true
printf '\n=== IQ files ===\n'
find /etc/iqfiles -maxdepth 1 -type f -name '*imx415*' -print 2>/dev/null || true
printf '\n=== DRM / memory / storage ===\n'
ls -l /dev/dri/ 2>/dev/null || true
free -h
df -h
