#!/bin/bash
# Usage: bash meta-rk3576-product/build.sh WORK POKY [bitbake arguments ...]
set -eo pipefail
umask 022
layer=$(realpath "$(dirname "$0")")
work=$(realpath "$1")
poky=$(realpath "$2")
shift 2
test "$(git -C "$poky" rev-parse HEAD)" = 0096c7084e2bcfb9f136e827a7fe94920744ac6a
git -C "$poky" diff --quiet HEAD --
for tool in dtc fdtget fdtput cpio cc mkimage; do command -v "$tool" >/dev/null; done
cd "$work/inputs"
sha256sum -c "$layer/inputs.sha256"
test -s camera.tar.gz
sha256sum camera.tar.gz > "$work/camera.sha256"
mkdir -p "$work/vendor"
tar xf meta-rauc.tar.gz -C "$work/vendor"
cd "$work"
export TMPDIR=$work/tmp-host XDG_CACHE_HOME=$work/tmp-host/cache
mkdir -p "$XDG_CACHE_HOME"
source "$poky/oe-init-build-env" "$work/out" >/dev/null
cat >conf/bblayers.conf <<EOF
POKY_BBLAYERS_CONF_VERSION = "2"
BBPATH = "\${TOPDIR}"
BBFILES ?= ""
BBLAYERS = "$poky/meta $poky/meta-poky $work/vendor/meta-rauc $layer"
EOF
cat >conf/local.conf <<EOF
MACHINE = "kickpi-k7"
DISTRO = "k7"
PACKAGE_CLASSES = "package_ipk"
EXTRA_IMAGE_FEATURES = ""
PATCHRESOLVE = "noop"
CONF_VERSION = "2"
DL_DIR = "${K7_DL:-$work/downloads}"
SSTATE_DIR = "${K7_SSTATE:-$work/sstate-cache}"
BB_NUMBER_THREADS = "4"
PARALLEL_MAKE = "-j 4"
BB_NO_NETWORK = "${K7_OFFLINE:-1}"
BB_GIT_SHALLOW = "1"
hostname:pn-base-files = "kickpi-k7"
DISTRO_FEATURES:append = " rauc"
PACKAGECONFIG:pn-rauc = "nocreate"
RRECOMMENDS:remove:pn-rauc = "rauc-mark-good"
PACKAGECONFIG:pn-squashfs-tools = "gzip xz reproducible"
PACKAGECONFIG:pn-squashfs-tools-native = "gzip xz reproducible"
EOF
exec bitbake "${@:-rk3576-camera-image}"

