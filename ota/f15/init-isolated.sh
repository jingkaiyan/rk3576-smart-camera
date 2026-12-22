#!/bin/bash
# Only for an empty test environment. Existing issuers must never be overwritten.
set -euo pipefail
umask 077
d=${1:-$PWD/build/f15}
vault=${2:-$HOME/.local/share/k7-f15-lab}
test -s "$d/device.csr"
test ! -e "$vault"
mkdir -m700 "$vault"
exec bwrap --unshare-all --die-with-parent --clearenv --setenv PATH /usr/bin:/bin --setenv HOME /worker \
 --ro-bind /usr /usr --symlink usr/lib /lib --symlink usr/lib64 /lib64 --symlink usr/bin /bin \
 --proc /proc --dev /dev --tmpfs /tmp --bind "$vault" /worker/.local/share/k7-f15-lab \
 --bind "$d" /out --ro-bind "$PWD/ota/f15/lab-pki.py" /issue.py python3 /issue.py /out
