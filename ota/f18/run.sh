#!/bin/sh
set -eu
cd /run/f18
exec 9>/run/k7-system-slot.lock
flock -n 9 || exit 75
mode=$1
case "$mode" in
 retry|warm|adapt) sha=f94bc0db69e6d0726b9c50826e3379d0b704b5e0ea0ec0e45d4c14593af54425;hash=65ace7705e948de7208d33b6b8d8817a1b207b1b47e959b638005e9275d69eca;;
 plain|local|baseline) sha=f4a1c8a4d86c5d0c933408cca7c401e2e40f63f0b7b90e04367c59f7991d505e;hash=608c796c3e04d6cdb33fa283b6854cd4ae68286a4cbbc33e6bda19d67c6f01fa;;
 *) exit 64;;
esac
url=https://10.16.48.202:38879/$mode/$sha
test "$(grep -c '^device=/dev/loop' slots.conf)" = 6
grep -qx bootloader=noop slots.conf
test "$(stat -f -c %T slots)" = tmpfs
i=0
for dev in $(sed -n 's/^device=//p' slots.conf);do
  i=$((i+1))
  if [ $((i%2)) = 1 ];then test "$(blockdev --getro "$dev")" = 1
  else
    case "$(cat /sys/block/${dev##*/}/loop/backing_file)" in
     /run/f18/slots/rootfs|/run/f18/slots/linear|/run/f18/slots/hdr) ;;
     *) exit 1;;
    esac
  fi
done
date +%s
if [ "$mode" = baseline ];then
 curl -fsS --cacert ca.pem --key test.key --cert test.pem --max-time 150 -o /dev/null -w 'bytes=%{size_download} seconds=%{time_total}\n' "$url"
 exit 0
fi
if [ "$mode" = local ];then
 ./rauc -c slots.conf install --override-boot-slot=A --require-manifest-hash="$hash" /data/rauc/download/candidate.raucb
else
 ./rauc -c slots.conf install --override-boot-slot=A --require-manifest-hash="$hash" --tls-ca="$PWD/ca.pem" --tls-cert="$PWD/test.pem" --tls-key="$PWD/test.key" "$url"
fi
date +%s
dd if=slots/rootfs bs=4096 count=252895 |sha256sum
sha256sum slots/linear slots/hdr
date +%s
echo FINISHED
