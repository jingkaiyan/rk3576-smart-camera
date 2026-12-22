"""Pinned spare only. Equal generations with conflicting selections force p4."""
import sys,runpy,struct,hashlib,subprocess as sp
from pathlib import Path
from card import record
if len(sys.argv)!=3 or sys.argv[1] not in ['inject','restore']:raise SystemExit('inject|restore HOST')
ctx=runpy.run_path(str(Path(__file__).with_name('select.py')))
ssh=ctx['ssh']
guard=ctx['guard'].replace('$(readlink -f /dev/k7-control)','$(readlink -f /dev/k7-system)p11')
if sys.argv[1]=='inject':
    guard+='grep -q "^slot=b mode=linear " /data/boot/selection-last\ngrep -qx e2-f12-b /etc/k7-release-id\n'
else:
    guard+='grep -q "^slot=r reason=recovery-fit " /data/boot/selection-last\ngrep -qx e2-f12-r /etc/k7-release-id\ngrep -Fq " $(cat /sys/class/block/${d%p11}p8/dev) / / " /proc/self/mountinfo\n'.replace('${d%p11}p8','$(basename "$d" p11)p8')
def read():
    return sp.check_output(ssh+[guard+'dd if="$d" bs=512 count=129 2>/dev/null'])
raw=read()
if len(raw)!=66048:raise ValueError('size')
if sys.argv[1]=='inject':
    seq,i,idx=ctx['decode'](raw)
    if idx!=1:raise ValueError('expect linear-b')
    Path('build/f12/pre-conflict.bin').write_bytes(raw)
    sector=128-i
    b=record(0,seq)
else:
    seq=struct.unpack_from('<I',raw,8)[0]
    if {raw[:512],raw[-512:]}!={record(0,seq),record(1,seq)}:raise ValueError('unexpected conflict')
    sector=0 if raw[:512]==record(0,seq) else 128
    b=record(1,seq+1)
cmd=guard+"""exec 9>/run/k7-system-slot.lock
flock -n 9
test "$(dd if="$d" bs=512 count=129 2>/dev/null|sha256sum|cut -d' ' -f1)" = %s
dd of="$d" bs=512 seek=%d count=1
sync
"""%(hashlib.sha256(raw).hexdigest(),sector)
sp.run(ssh+[cmd],input=b,check=True)
if read()!=raw[:sector*512]+b+raw[sector*512+512:]:raise IOError('readback')
print(sys.argv[1],seq,sector,'verified')
