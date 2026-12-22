"""Spare only. Invalidate a confirmed-root fault after offline repair."""
import hashlib,struct,zlib,sys,subprocess as sp
from pathlib import Path
op,host=sys.argv[1:]
ssh="ssh -o BatchMode=yes -o ConnectTimeout=6 -o StrictHostKeyChecking=yes -o UserKnownHostsFile=build/f12/test_hosts -o HostKeyAlias=192.168.0.166".split()+["root@"+host]
guard="""set -e
disk=$(readlink -f /dev/k7-system)
test "$(cat /sys/class/block/${disk##*/}/device/cid)" = 035344534433324785c3aa35e7015c3b
d=${disk}p11
test "$(blkid -s PARTLABEL -o value "$d")" = k7ctrl
test "$(cat /sys/class/block/${d##*/}/size)" = 8192
"""
def read():
    return sp.check_output(ssh+[guard+"dd if=$d bs=512 count=129 2>/dev/null"])
def record(slot,n):
    p=struct.pack("<4sBBBBI",b"K7AB",2,slot,255,0,n).ljust(508,b"\0")
    return p+struct.pack("<I",zlib.crc32(p))
def gen(raw):return struct.unpack_from("<I",raw,8)[0]
before=Path("build/g6final/before-rescue")
def require(cond):
    if not cond:raise ValueError("unexpected state")
raw=read()
require(len(raw)==66048)
if op=="backup":
    guard+="""
grep -qx g6-2 /etc/k7-release-id
grep -q '^slot=a mode=linear ' /data/boot/selection-last
"""
    status=sp.check_output(ssh+[guard+"k7-bootctl status"],text=True)
    require("active=linear-a confirmed=linear-a trial=- " in status and "trial_boot=0 valid=11" in status)
    with before.open("xb") as f:f.write(raw)
elif op=="restore":
    guard+="""
grep -q '^slot=r reason=recovery-fit ' /data/boot/selection-last
grep -qx e2-f12-r /etc/k7-release-id
grep -Fq " $(cat /sys/class/block/${disk##*/}p8/dev) / / " /proc/self/mountinfo
"""
else:raise ValueError(op)
saved=before.read_bytes()
n=max(gen(saved),gen(saved[65536:]))
require(n<0xfffffff0 and n>0)
off=65536 if gen(saved)==n else 0
require(saved[65536-off:66048-off]==record(0,n))
require(raw==saved)
if op=="backup":
    print("saved", n)
    sys.exit()
guard+=f"""
test -f /run/g6-repaired
dd if=$d bs=512 skip=256 count=1 2>/dev/null | grep -a -q '^K7ROOT {n} a$'
"""
payload=record(0,n+1)
cmd=guard+f"""
exec 9>/run/k7-system-slot.lock
flock -n 9
test "$(dd if=$d bs=512 count=129 2>/dev/null|sha256sum|cut -d' ' -f1)" = {hashlib.sha256(raw).hexdigest()}
dd of=$d bs=512 count=1 seek={off//512}
sync
"""
sp.run(ssh+[cmd],input=payload,check=True)
require(read()==raw[:off]+payload+raw[off+512:])
print(op,n,off,"readback OK")
