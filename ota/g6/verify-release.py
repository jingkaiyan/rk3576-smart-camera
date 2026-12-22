"""Verify both actual CMS signatures and payloads. No mount, network or device writes."""
from pathlib import Path
import os,base64,hashlib,subprocess as sp,tempfile,sys
root=Path(os.environ.get('K7_OTA_TEST_DIR','build/g6')).resolve()
out=root/'test-only'
rauc=Path('build/f14/hostbuild/rauc').resolve()
def call(*a,**kw):
    return sp.run(a,check=True,**kw)
def require(condition):
    if not condition: raise ValueError('candidate mismatch')
call('sha256sum','-c','SHA256SUMS',cwd=out)
for slot in 'ab':
    file=out/(slot+'-full.raucb')
    with tempfile.TemporaryDirectory(dir=root) as work:
        extracted=Path(work)/'unpacked'
        call(rauc,'extract','--keyring='+str(out/'ring.pem'),'--confopt=keyring:check-crl=true',
             '--confopt=keyring:check-purpose=codesign',file,extracted)
        for name in ['rootfs.img','linear-'+slot+'.img','hdr-'+slot+'.img']:
            call('cmp',extracted/name,root/'artifacts/k7-unsigned'/slot/name)
        sha=hashlib.sha256()
        chunks=[]
        with file.open('rb') as f:
            for buf in iter(lambda:f.read(4194304),b''):
                sha.update(buf)
                chunks.append(hashlib.sha256(buf).hexdigest())
        sig,content=(out/(sha.hexdigest()+'.idx')).read_bytes().split(b'\n',1)
        sign=Path(work)/'signature'
        sign.write_bytes(base64.b64decode(sig,validate=True))
        call('openssl','dgst','-sha256','-verify',out/'manifest.pub','-signature',sign,input=content)
        header=f'K7CHUNK1 {sha.hexdigest()} {file.stat().st_size} 4194304'
        require(content.decode().splitlines()==[header]+chunks)
        print('PASS',slot,file.stat().st_size,len(chunks),'blocks, all images match')
