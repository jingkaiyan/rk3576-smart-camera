#!/bin/bash
set -euo pipefail
mkdir -m700 "$2"
exec bwrap --unshare-all --die-with-parent --clearenv --setenv PATH /usr/bin:/bin \
 --ro-bind /usr /usr --symlink usr/lib /lib --symlink usr/lib64 /lib64 --symlink usr/bin /bin \
 --proc /proc --dev /dev --tmpfs /tmp --ro-bind "$1" /in --bind "$2" /out \
 --ro-bind "$HOME/.local/share/k7-f15-lab/issuer" /issuer \
 --ro-bind "$PWD/ota/f15/renew.py" /renew.py python3 /renew.py
