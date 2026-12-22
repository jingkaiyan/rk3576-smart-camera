SUMMARY = "K7 native perf with DWARF unwinding, BPF and companion binutils"
DESCRIPTION = "Prebuilt ARM64 diagnostics from the pinned BSP runtime, isolated from the multimedia library path"
LICENSE = "GPL-2.0-only & GPL-3.0-or-later & LGPL-2.1-or-later & BSD-2-Clause & BSD-3-Clause & MIT & Apache-2.0 & Zlib & GPL-2.0-or-later"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/GPL-2.0-only;md5=801f80980d171dd6425610833a22dbe6"
COMPATIBLE_MACHINE = "kickpi-k7"
PACKAGE_ARCH = "${MACHINE_ARCH}"
FILESEXTRAPATHS:prepend := "${G5_INPUTS}:"
SRC_URI = "file://runtime.tar.gz;unpack=0"
S = "${WORKDIR}"
EXCLUDE_FROM_SHLIBS = "1"
INHIBIT_PACKAGE_STRIP = "1"
INHIBIT_PACKAGE_DEBUG_SPLIT = "1"
RDEPENDS:${PN} = "glibc libgcc libstdc++"
# Bundled plugins, upstream analysis scripts and private ELF dependencies.
SKIP_FILEDEPS:${PN} = "1"
INSANE_SKIP:${PN} = "already-stripped ldflags dev-so"
FILES:${PN} += "/opt/rk3576/tools/perf /opt/rk3576/bin/perf"

do_install() {
    tar --no-same-owner -xzf ${WORKDIR}/runtime.tar.gz -C ${D} opt/rk3576/tools/perf opt/rk3576/bin/perf
    install -d ${D}${bindir}
    for cmd in perf addr2line objdump; do
        test -x ${D}/opt/rk3576/tools/perf/bin/$cmd || bbfatal "Missing $cmd"
    done
    test -x ${D}/opt/rk3576/bin/perf || bbfatal "Missing perf wrapper"
    ln -s /opt/rk3576/bin/perf ${D}${bindir}/perf
    for cmd in addr2line objdump; do
        printf '%s\n' '#!/bin/sh' 'export LD_LIBRARY_PATH=/opt/rk3576/tools/perf/lib' \
            "exec /opt/rk3576/tools/perf/bin/$cmd \"\$@\"" >${D}${bindir}/$cmd
        chmod 0755 ${D}${bindir}/$cmd
    done
}
