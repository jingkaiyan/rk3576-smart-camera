import base64,hashlib,os,sys,time,tempfile
from pathlib import Path
from cryptography.hazmat.primitives import hashes,serialization
from cryptography.hazmat.primitives.asymmetric import ec
base=Path('ota').resolve()
sys.path[:0]=[str(base/'f16'),str(base/'f17')]
from ranges import Store,permitted,MODEL
from release import manifest
artifacts=Path('build/g6/test-only').resolve()
key=ec.generate_private_key(ec.SECP256R1())
def offer(slot):
    bundle=artifacts/(slot.lower()+'-full.raucb')
    with bundle.open('rb') as stream:
        h=hashlib.sha256()
        for b in iter(lambda:stream.read(1048576),b''):h.update(b)
    sha=h.hexdigest()
    os.link(bundle,sha+'.raucb')
    now=int(time.time())
    body=f'K7TEST1 {MODEL} stable {slot} 1.14.0 {bundle.stat().st_size} {sha} {now} {now+600}\n'.encode()
    Path(slot).write_bytes(body+base64.b64encode(key.sign(body,ec.ECDSA(hashes.SHA256())))+b'\n')
    store.admin('publish',slot,'100','1')
    return sha

with tempfile.TemporaryDirectory(dir=artifacts.parent) as tmp:
    os.chdir(tmp)
    Path('manifest.pub').write_bytes(key.public_key().public_bytes(serialization.Encoding.PEM,
                                                                    serialization.PublicFormat.SubjectPublicKeyInfo))
    store=Store()
    devices=['a'*64,'b'*64,'c'*64]
    for d in devices:store.admin('enable',d)
    a,b=offer('A'),offer('B')
    store.db.close()
    store=Store()
    def query(i,slot):
        return store.api(devices[i],'/v1/check',f'{MODEL} stable {slot} 1.13.0')
    for i,slot,sha,other in [(0,'A',b,a),(1,'B',a,b)]:
        code,data=query(i,slot)
        assert code==200 and manifest(data)[0]==sha
        assert permitted(store.db,devices[i],sha)
        assert not permitted(store.db,devices[i],other)
    for j in range(2):
        assert store.api(devices[0],'/v1/result',b+' rollback')[0]==204
    assert query(2,'A')[0]==204 and query(2,'B')[0]==200
    assert store.api(devices[0],'/v1/result',b+' confirmed')[0]==409
    store.db.close()
    print('PASS both slots published, opposite offer, range authorization, idempotent report and pause')
