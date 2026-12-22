#!/bin/bash
set -euo pipefail
# Mount only the current signing leaf. No issuer directory, no external network.
d=$PWD/build/f15
s=$HOME/.local/share/k7-f15-lab/signer
h=/worker/.local/share/k7-f15-lab/signer
exec bwrap --unshare-all --die-with-parent --clearenv --setenv HOME /worker --setenv PATH /usr/bin:/bin \
 --ro-bind /usr /usr --symlink usr/lib /lib --symlink usr/lib64 /lib64 --symlink usr/bin /bin \
 --ro-bind /etc/ssl /etc/ssl --proc /proc --dev /dev --tmpfs /tmp --tmpfs /dev/shm \
 --ro-bind "$s/c.key" "$h/c.key" --ro-bind "$s/c.crt" "$h/c.crt" \
 --ro-bind "$PWD/build/f14/hostbuild/rauc" /job/build/f14/hostbuild/rauc \
 --ro-bind "$PWD/ota/f15/signer.py" /job/signer.py \
 --bind "$d" /job/build/f15 --ro-bind "$d/release" /job/build/f15/release \
 --chdir /job python3 signer.py serve "$1"
