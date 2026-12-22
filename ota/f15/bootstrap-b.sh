#!/bin/sh
# F14 spare card only. Stage configuration before replacing the active keyring.
set -eu
cd /run/f15
test "$(cat /etc/k7-release-id)" = f14-1
k7-bootctl status |grep 'active=linear-b confirmed=linear-b trial=- .*trial_boot=0 valid=11'
test ! -e /data/rauc/pki/current
d=layer/recipes-core/k7-ota/files
test ! -e /usr/bin/openssl
cp usr/bin/openssl /usr/bin/
cp "$d"/identity.pem "$d"/policy.pub /etc/rauc/
cp -r "$d"/initial /etc/rauc/
for f in k7-trust k7-enroll k7-version-check;do
 cp "$d/$f" /usr/sbin/
 chmod 755 "/usr/sbin/$f"
done
k7-enroll /run/f15/client.crt
k7-trust /etc/rauc/initial
exec 9>/run/k7-system-slot.lock
flock -n 9
K7_LOCK_HELD=1 k7-bootctl status |grep 'active=linear-b confirmed=linear-b trial=- .*trial_boot=0 valid=11'
echo 1.4.0 >/etc/k7-version
echo 1.4.0 >/data/rauc/version-B
for f in k7-install k7-pre k7-post;do
 case "$f" in k7-install) src=$f;; *) src=k7-check;; esac
 cp "$d/$src" "/usr/sbin/$f.next"
 chmod 755 "/usr/sbin/$f.next"
 mv "/usr/sbin/$f.next" "/usr/sbin/$f"
done
cp layer/recipes-core/rauc/files/system.conf /etc/rauc/system.next
mv /etc/rauc/system.next /etc/rauc/system.conf
sync
