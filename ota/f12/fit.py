from pathlib import Path as P
import shutil,subprocess as sp
out=P("build/f12")
init=out/"initrd"
if not init.exists():shutil.copytree("build/yocto-layout/slot-initrd",init,symlinks=True)
s=P("bsp/yocto/k7-slot-init").read_text()
for mode in ("linear","hdr2"):
 for slot in "ab":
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
    (init/"init").write_text(text)
    sp.run(["sh","-n","init"],cwd=init,check=True)
    sp.run(["bash","-ec","set -o pipefail; find . -print0 | sort -z | cpio --null -o -H newc -R 0:0 | gzip -n >../init.gz"],cwd=init,check=True)
    sp.run(["python3","bsp/yocto/pack-boot.py",f"build/yocto-layout/release/boot-{mode}.img",out/name,"--initrd",out/"init.gz"],check=True)
