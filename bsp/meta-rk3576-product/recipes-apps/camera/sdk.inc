inherit deploy
SRC_URI += "file://environment-setup"
do_deploy() {
    sdk=${WORKDIR}/project-sdk
    install -d "$sdk/app"
    cp -a ${RECIPE_SYSROOT_NATIVE} "$sdk/native"
    cp -a ${RECIPE_SYSROOT} "$sdk/target"
    cp -a ${TMPDIR}/sysroots-uninative/${BUILD_ARCH}-linux "$sdk/uninative"
    cp -a ${S}/opt/k7-media/lib "$sdk/media"
    install -m644 ${WORKDIR}/environment-setup "$sdk/"
    for a in abi qt-host camera; do
        tar xf ${G5_INPUTS}/$a.tar.gz -C "$sdk/app"
    done
    cp ${WORKDIR}/app/Makefile ${WORKDIR}/app/probe.cpp "$sdk/app/"
    tar --sort=name --mtime=@1700000000 --owner=0 --group=0 -C "$sdk" -cf - . | gzip -1n >${DEPLOYDIR}/rk3576-project-sdk.tar.gz
}
do_deploy[cleandirs] += "${WORKDIR}/project-sdk"
addtask deploy after do_compile before do_build

