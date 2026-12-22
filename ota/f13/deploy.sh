#!/bin/bash
# Run from project root after build.sh and compile.sh. Only the pre-F13 spare.
set -euo pipefail
host=${HOST:-kickpi-k7.local}
hosts=$PWD/build/f12/test_hosts
cd build/f13
cmp -n 2097152 p1.img <(tail -c 2097152 p1.img)
sha256sum -c checks
tar cf - k7-bootctl k7-trial.* watchdog.conf install.sh p1.img checks |
ssh -o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=yes -o UserKnownHostsFile="$hosts" -o HostKeyAlias=192.168.0.166 root@"$host" 'set -e; mkdir -p /run/f13; cd /run/f13; tar xf -; sh install.sh'
