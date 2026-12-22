#!/bin/sh
set -eu
disk=$(readlink -f /dev/k7-system)
test "$(cat /sys/class/block/${disk##*/}/device/cid)" = 035344534433324785c3aa35e7015c3b
test "$(cat /etc/k7-release-id)" = f112-1
k7-bootctl status | grep '^active=linear-a confirmed=linear-a trial=- .*trial_boot=0 valid=11$'
stat=/sys/class/block/${disk##*/}p7/stat
base=$(awk "{print \$7}" "$stat")
pkg=/opt/k7-ota-cache/candidate.raucb
echo 'a7272cdffd15b187d2f858bf057102895091a92ef4633ed9900a558d7f2950c1  /opt/k7-ota-cache/candidate.raucb' | sha256sum -c -
k7-install "$pkg" >/run/partial-install.log 2>&1 &
job=$!
while kill -0 "$job" 2>/dev/null; do
 for p in $(pidof rauc || true); do
  grep -aq 'override-boot-slot=A' /proc/$p/cmdline || continue
  sector=$(awk "{print \$7}" "$stat")
  bytes=$(((sector-base)*512))
  if [ "$bytes" -gt 201326592 ]; then
    kill -STOP "$p"
    echo "STOP $p bytes=$bytes"
    grep State /proc/$p/status
    wait "$job"
    exit 1
  fi
 done
 sleep 0.2
done
exit 1
