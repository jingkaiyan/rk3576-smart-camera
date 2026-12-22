import os,sys,zlib,struct,subprocess as sp,json,hashlib
from pathlib import Path as P
def record(index,seq):
    b=struct.pack('<4sBBBBI',b'K7AB',1,index%2,index//2,0,seq).ljust(508,b'\0')
    return b+struct.pack('<I',zlib.crc32(b))
def layout(name):
    return json.loads(sp.check_output(['sfdisk','-J',name]))['partitiontable']['partitions']
def flash():
    if sys.argv[1:]!=['--erase-f12-000000000819']:raise SystemExit('explicit test card only')
    os.chdir('build/f12')
    dev='/dev/sdb'
    size=31914983424
    if sp.check_output(['lsblk','-bdno','SERIAL,TRAN,RM,SIZE',dev]).split()!=[b'000000000819',b'usb',b'1',str(size).encode()]:raise SystemExit('wrong device')
    if '/dev/sdb' in P('/proc/mounts').read_text() or len(layout(dev))!=6:raise SystemExit('unexpected disk')
    parts=layout('layout.img')
    files={1:'u-boot/uboot.img',3:'linear-a/boot.img',4:'../yocto-layout/release/boot-recovery.img',6:'root-a.img',7:'root-b.img',8:'root-r.img',9:'data.img',10:'linear-b/boot.img',11:'control',12:'hdr2-a/boot.img',13:'hdr2-b/boot.img'}
    P('control').write_bytes(record(0,1).ljust(65536,b'\0')+record(0,2))
    P('misc').write_bytes(bytes(4194304))
    files[2]='misc'
    for i,path in files.items():
        if not 0<P(path).stat().st_size<=parts[i-1]['size']*512:raise ValueError(path)
    if P('loader.raw').stat().st_size!=8355840:raise ValueError('loader')
    fd=os.open(dev,os.O_RDWR|os.O_EXCL)
    checks=[]
    def put(name,start,offset=0,length=None):
        length=length or P(name).stat().st_size
        print('writing',name,start,length,flush=True)
        h=hashlib.sha256()
        with open(name,'rb') as f:
            f.seek(offset)
            for pos in range(0,length,1048576):
                n=min(length-pos,1048576)
                data=f.read(n)
                if len(data)!=n or os.pwrite(fd,data,start+pos)!=n:raise IOError(name)
                h.update(data)
        os.fsync(fd)
        checks.append((name,start,length,h.digest()))
    put('loader.raw',32768)
    for i,name in files.items():put(name,parts[i-1]['start']*512)
    put('layout.img',size-33*512,size-33*512,33*512)
    put('layout.img',0,0,32768)
    os.posix_fadvise(fd,0,0,os.POSIX_FADV_DONTNEED)
    for name,start,length,digest in checks:
        h=hashlib.sha256()
        for pos in range(0,length,1048576):
            h.update(os.pread(fd,min(length-pos,1048576),start+pos))
        if digest!=h.digest():raise IOError(name)
        print('verified',name,h.hexdigest(),flush=True)
    os.close(fd)
    if [(p['name'],p['start'],p['size']) for p in layout(dev)]!=[(p['name'],p['start'],p['size']) for p in parts]:raise ValueError('GPT')
    print('F12_CARD_OK')
if __name__=='__main__':flash()
