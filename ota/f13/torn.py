"""Inject one bad confirm sector only on a pinned test A trial; never touch newest."""
import subprocess as sp, struct, hashlib, zlib
ssh="ssh -o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=yes -o UserKnownHostsFile=build/f12/test_hosts -o HostKeyAlias=192.168.0.166 root@192.168.0.167".split()
guard="""set -e
test "$(cat /etc/k7-release-id)" = e2-f12-a
k7-bootctl status |grep -q 'active=linear-a confirmed=linear-b trial=linear-a left=0 .*trial_boot=1 valid=11'
d=/dev/k7-control
"""
def read():
    return sp.check_output(ssh+[guard+'dd if=$d bs=512 count=129 2>/dev/null'])
raw=read()
def check(ok):
    if not ok:raise RuntimeError('unexpected spare card state')
check(len(raw)==66048)
def gen(p):return struct.unpack_from('<I',p,8)[0]
copies=[raw[:512],raw[-512:]]
idx=min(range(2),key=lambda i:gen(copies[i]))
seq=gen(copies[1-idx])
check(seq==gen(copies[idx])+1)
bad=struct.pack('<4sBBBBI',b'K7AB',2,0,255,0,seq+1)+copies[idx][12:]
check(zlib.crc32(bad[:508])!=int.from_bytes(bad[508:],'little'))
cmd=guard+"""exec 9>/run/k7-system-slot.lock
flock -n 9
test "$(dd if=$d bs=512 count=129 2>/dev/null|sha256sum|cut -d' ' -f1)" = %s
dd of=$d bs=512 count=1 seek=%d
sync
blockdev --flushbufs $d
exec 9>&-
k7-bootctl status |grep 'active=linear-a confirmed=linear-b trial=linear-a left=0 generation=%d .*valid=%s'
"""%(hashlib.sha256(raw).hexdigest(),128*idx,seq,['01','10'][idx])
sp.run(ssh+[cmd],input=bad,check=True)
