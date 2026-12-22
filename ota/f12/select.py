"""Run on Ubuntu. Only the pinned F12 test host and its control partition."""
import subprocess as sp,sys,struct,zlib
from pathlib import Path
from card import record
ssh=['ssh','-o','BatchMode=yes','-o','ConnectTimeout=5','-o','StrictHostKeyChecking=yes','-o','UserKnownHostsFile=build/f12/test_hosts','-o','HostKeyAlias=192.168.0.166','root@'+(sys.argv[2] if len(sys.argv)>2 else 'kickpi-k7.local')]
guard="""set -e
test -e /data/boot/selection-last
d=$(readlink -f /dev/k7-control)
test "$d" = "$(readlink -f /dev/k7-system)p11"
test "$(blkid -s PARTLABEL -o value "$d")" = k7ctrl
test "$(cat /sys/class/block/${d##*/}/size)" = 8192
"""
def fetch():
    return sp.check_output(ssh+[guard+'dd if="$d" bs=512 count=129 2>/dev/null'])
def decode(b):
    if any(b[offset:offset+5]==b'K7AB\x02' for offset in (0,65536)):
        raise ValueError('F13 state present: use k7-bootctl')
    values=[]
    for i in [0,128]:
        p=b[i*512:i*512+512]
        seq=struct.unpack_from('<I',p,8)[0]
        idx=p[5]+2*p[6]
        if seq and idx<4 and p==record(idx,seq):values.append((seq,i,idx))
    if not values or (len(values)==2 and values[0][0]==values[1][0] and values[0][2]!=values[1][2]):raise ValueError('invalid records')
    return max(values)
if __name__=='__main__':
    modes=['linear-a','linear-b','hdr2-a','hdr2-b']
    command=sys.argv[1]
    raw=fetch()
    seq,i,idx=decode(raw)
    print('next',modes[idx],seq)
    if command=='status':
        sp.run(ssh+[guard+'cat /data/boot/selection-last /etc/k7-release-id;awk \'$5=="/" {print $3}\' /proc/self/mountinfo;readlink /dev/k7-boot;pidof video_ui || true;grep mainpath /proc/rkisp-vir2 || true'],check=True)
    else:
        goal=modes.index(command)
        rec=record(goal,seq+1)
        import hashlib
        cmd=guard+"""exec 9>/run/k7-system-slot.lock
flock -n 9
test "$(dd if="$d" bs=512 count=129 2>/dev/null|sha256sum|cut -d' ' -f1)" = %s
dd of="$d" bs=512 seek=%d count=1
sync
"""%(hashlib.sha256(raw).hexdigest(),128-i)
        sp.run(ssh+[cmd],input=rec,check=True)
        if decode(fetch())!=(seq+1,128-i,goal):raise RuntimeError('readback failed')
        print('record verified',command)
