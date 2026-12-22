#!/bin/bash
set -euo pipefail
umask 077
cd /data/e2-rollback
test "$(cat /data/boot/state)" = 'active b b'
test "$(cat /etc/k7-slot)" = b
test ! -e b.img.gz
test "$(stat -c %s b.img)" = 5368709120
test ! -L b.img
sha256sum -c release.sha256
rm -f release.raw
gzip -c b.img >b.img.gz.part
sum=$(gzip -dc b.img.gz.part |sha256sum|cut -d' ' -f1)
test "$sum" = "$(cut -d' ' -f1 SHA256SUMS)"
mv b.img.gz.part b.img.gz
sha256sum b.img.gz >compressed.sha256
sync
rm -- b.img
sync
echo E2_ARCHIVE_VERIFIED
