from pathlib import Path as P
import shutil,subprocess as sp
out=P("build/f14")
import sys
bootstrap=sys.argv[1:]==["--bootstrap"]
if sys.argv[1:] and not bootstrap:raise SystemExit("usage: fit.py [--bootstrap]")
init=out/("initrd" if bootstrap else "release-initrd")
if not init.exists():shutil.copytree("build/yocto-layout/slot-initrd",init,symlinks=True, ignore=None if bootstrap else shutil.ignore_patterns("dropbear","hostkey","authorized_keys"))
s=P("bsp/yocto/k7-slot-init").read_text()
if not bootstrap:
    assert not (init/"etc/dropbear/hostkey").exists()
    s=s[:s.index("    for nic")]+"    sync\n    reboot -f\n"+s[s.index("    while :;"):]
for mode in (["linear"] if bootstrap else ["linear","hdr2"]):
 for slot in ("a" if bootstrap else "ab"):
    name=mode+"-"+slot
    part={"linear-a":3,"linear-b":10,"hdr2-a":12,"hdr2-b":13}[name]
    text=s[:s.index("write_state()")].replace('p3" /dev/k7-boot',f'p{part}" /dev/k7-boot')
    text+=f"""slot={slot}
mode={mode}
ln -s "${{disk}}p11" /dev/k7-control
mount -t ext4 -o rw /dev/k7-root-$slot /newroot || rescue "root mount"
[ "$(cat /newroot/etc/k7-slot)" = "$slot" ] || rescue "slot mismatch"
[ "$(cat /newroot/etc/k7-release-id)" = "e2-f12-$slot" ] || rescue "release mismatch"
chroot /newroot /bin/sh -c 'test -x /sbin/init' || rescue "bad root"
echo "slot=$slot mode=$mode fit=p{part} release=e2-f12-$slot" >/run/k7-pair
cat /run/k7-pair >/state/boot/selection-last
""" + s[s.index("mkdir -p /newroot/data"):]
    if not bootstrap:
        if name=="linear-a":name+="-release"
        text=text.replace('e2-f12-$slot','f14-1').replace('[ "$(cat /newroot/etc/k7-slot)" = "$slot" ] || rescue "slot mismatch"', 'ln -s "/dev/k7-root-$slot" /dev/k7-active')
        text=text.replace('chroot /newroot', 'echo "$slot" >/newroot/etc/k7-slot || rescue "slot marker"\nchroot /newroot')
    (init/"init").write_text(text)
    sp.run(["sh","-n","init"],cwd=init,check=True)
    sp.run(["bash","-ec","set -o pipefail; find . -print0 | sort -z | cpio --null -o -H newc -R 0:0 | gzip -n >../init.gz"],cwd=init,check=True)
    sp.run(["python3","bsp/yocto/pack-boot.py",f"build/yocto-layout/release/boot-{mode}.img",out/name,"--kernel","build/f1/kernel/arch/arm64/boot/Image","--initrd",out/"init.gz"],check=True)
