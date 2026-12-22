#!/bin/sh
set -eu
cd /run/f15
check() {
  if rauc info "probes/$1.raucb" >probe.log 2>&1;then
    test "$2" = pass
    grep 'Verified inline' probe.log
  else
    test "$2" != pass
    grep "$2" probe.log
  fi
}
check a pass
check b 'local issuer'
check x 'local issuer'
k7-trust 2
check a pass
check b pass
check c pass
cp -r 3 altered
echo '#' >> altered/ring.pem
if k7-trust altered;then exit 1;fi
check a pass
k7-trust 3
check a revoked
check b revoked
check c pass
k7-trust 4
if k7-trust 2;then exit 1;fi
check a 'local issuer'
check b revoked
check c pass
check x 'local issuer'
for p in old same c;do
 if k7-install "probes/$p.raucb" >probe.log 2>&1;then exit 1;fi
 case "$p" in
 c) grep -E 'missing image|wrong image' probe.log;;
 *) grep 'version denied' probe.log;;
 esac
done
k7-bootctl status
