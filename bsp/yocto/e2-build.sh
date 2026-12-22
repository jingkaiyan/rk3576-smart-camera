#!/bin/bash
set -eo pipefail
cd /home/yf_disk/jky/rk3576-yocto
source env.sh
umask 022
source sources/poky/oe-init-build-env "$PWD/e2/build" >/dev/null
exec bitbake "${@:-k7-camera-image}"
