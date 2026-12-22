#!/bin/sh
# Lab only: requires g2/g1 and the signed g3 in /run/k7-incoming.
set -eu
test "$(cat /data/k7-resources/state)" = "2 1 2"
d=$(mktemp -d /run/k7-test.XXXXXX)
trap 'rm -f "$d/fault.sh" "$d/result"; rmdir "$d"' EXIT
cd "$d"
sed '/^bound(){/a\    if [ "$(readlink /run/k7-live)" = /data/k7-resources/g3 ];then echo INJECT-g3-health-failure;return 1;fi' /usr/sbin/k7-resources >fault.sh
if sh fault.sh install >result 2>&1;then exit 2;fi
cat result
grep -q INJECT-g3 result
grep -q 'RECOVER g2' result
grep -q HEALTH result
test ! -d /data/k7-resources/g3
test "$(cat /data/k7-resources/state)" = "2 1 2"
k7-resources status;systemctl is-active rk3576-camera-monitor rk3576-events rk3576-panel;df -k /data
