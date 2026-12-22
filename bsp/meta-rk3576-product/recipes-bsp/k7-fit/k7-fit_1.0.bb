SUMMARY = "Linear CSI3 paired slot boot images for the K7 product"
LICENSE = "CLOSED"
inherit deploy
PACKAGE_ARCH = "${MACHINE_ARCH}"
FILESEXTRAPATHS:prepend := "${G5_INPUTS}:"
SRC_URI = "file://init-tools.tar.gz;subdir=initrd file://init.in file://fit.py file://bsp_fdt.py file://resource.img file://boot.its file://k7-csi3.dts file://k7-hdr.dts"
S = "${WORKDIR}"
do_compile[depends] += "k7-linux:do_deploy"
do_compile() {
    dtc -qq -I dts -O dtb -o k7-csi3.dtb k7-csi3.dts
    dtc -qq -I dts -O dtb -o k7-hdr.dtb k7-hdr.dts
    for mode in linear hdr2; do
    for slot in a b; do
        part=3
        if [ "$slot" = b ]; then part=10; fi
        tree=k7-csi3.dtb
        if [ "$mode" = hdr2 ]; then
            tree=k7-hdr.dtb
            part=12
            if [ "$slot" = b ]; then part=13; fi
        fi
        sed -e "s/@MODE@/$mode/g;s/@SLOT@/$slot/g;s/@PART@/$part/g;s/@ID@/${K7_RELEASE_ID}/g" init.in >initrd/init
        chmod 755 initrd/init
        sh -n initrd/init
        (cd initrd && find . -exec touch -h -d @1700000000 {} + && find . -print0 | LC_ALL=C sort -z | cpio --reproducible --null -o -H newc -R 0:0 >../init.cpio)
        gzip -n -c init.cpio >init.gz
        mkdir -p "$slot"
        cp "$tree" "$slot/fdt"
        cp resource.img "$slot/resource"
        cp ${DEPLOY_DIR_IMAGE}/Image "$slot/kernel"
        SOURCE_DATE_EPOCH=1700000000 python3 fit.py "$slot" init.gz
        mv "$slot/boot.img" "$mode-$slot.img"
    done
    done
}
do_deploy() {
    install -m644 k7-csi3.dtb ${DEPLOYDIR}/
    for s in a b; do
        install -m644 "linear-$s.img" "${DEPLOYDIR}/linear-$s.img"
        install -m644 "hdr2-$s.img" "${DEPLOYDIR}/hdr-$s.img"
    done
}
addtask deploy after do_compile before do_build

