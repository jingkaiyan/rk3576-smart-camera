"""Generate a separate Yocto layer from approved PUBLIC material only."""
import argparse,hashlib,re,shutil,subprocess,tempfile
from pathlib import Path
from cryptography import x509
from cryptography.hazmat.primitives import serialization as s
from cryptography.hazmat.primitives.asymmetric import ec

def check(v,msg):
    if not v: raise ValueError(msg)

def provision(public,dest,endpoint,approved,exercise=False):
    check(not dest.exists(),"destination already exists")
    check(re.fullmatch(r'[A-Za-z0-9.-]+:[1-9][0-9]{0,4}',endpoint)
          and int(endpoint.split(':')[1])<=65535 and len(endpoint)<=68,"endpoint")
    # fetch.c has a bounded 160-byte URL including a 64-character digest.
    files=['identity.pem','policy.pub','manifest.pub','tls.pem','k7-resource.pub','ring.pem','ring.sig']
    items={f:(public/f).read_bytes() for f in files}
    ledger=''.join(hashlib.sha256(b).hexdigest()+'  '+f+'\n' for f,b in sorted(items.items()))
    check(hashlib.sha256((endpoint+'\n'+ledger).encode()).hexdigest()==approved,'approval digest')
    label='k7-test' if exercise else 'k7-prod'
    check(items['ring.pem'].startswith(('# '+label+' 1\n').encode()),'wrong authority')
    prefix='K7 TEST' if exercise else 'K7 Product'
    ids=set()
    for f,b in items.items():
        if f.endswith('.sig'): continue
        check(b'PRIVATE KEY' not in b and (exercise or b'TEST' not in b),'secret or test label')
        if f.endswith('.pub'):
            k=s.load_pem_public_key(b)
            check(isinstance(k,ec.EllipticCurvePublicKey) and k.key_size==256,'expected EC public key')
            check(k.public_bytes(s.Encoding.PEM,s.PublicFormat.SubjectPublicKeyInfo)==b,'extra data')
        else:
            c=x509.load_pem_x509_certificate(b)
            check(c.extensions.get_extension_for_class(x509.BasicConstraints).value.ca,'CA required')
            check(exercise or 'TEST' not in c.subject.rfc4514_string(),'test CA')
            k=c.public_key()
            expected=c.public_bytes(s.Encoding.PEM)
            if f=='ring.pem':
                crl=x509.load_pem_x509_crl(b[b.index(b'-----BEGIN X509 CRL'):])
                check(crl.issuer==c.subject and crl.is_signature_valid(k),'invalid CRL')
                expected=('# '+label+' 1\n').encode()+expected+crl.public_bytes(s.Encoding.PEM)
            check(expected==b,'unexpected PEM content')
        ids.add(k.public_bytes(s.Encoding.DER,s.PublicFormat.SubjectPublicKeyInfo))
    check(len(ids)==6,'roles must have separate keys')
    subprocess.run(['openssl','dgst','-sha256','-verify','policy.pub','-signature','ring.sig','ring.pem'],cwd=public,check=True)
    source=Path(__file__).resolve().parents[2]/'bsp/meta-rk3576-product'
    with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
        layer=Path(temp)/'meta-rk3576-product'
        shutil.copytree(source,layer,ignore=shutil.ignore_patterns('__pycache__'))
        core=layer/'recipes-core'
        ota=core/'k7-ota/files'
        for f,b in items.items():
            folder=ota/'initial' if f.startswith('ring.') else (core/'k7-resources/files' if f=='k7-resource.pub' else ota)
            (folder/f).write_bytes(b)
        def edit(path,old,new):
            text=path.read_text()
            check(text.count(old)==1,str(path))
            path.write_text(text.replace(old,new))
        edit(core/'rauc/files/system.conf','K7 TEST release',prefix+' release')
        edit(ota/'k7-trust','k7-test',label)
        edit(ota/'k7-release','K7TEST1','K7TEST1' if exercise else 'K7PROD1')
        for path in [ota/'k7-release',core/'k7-download/files/fetch.c',core/'k7-download/files/k7-download',
                     layer/'recipes-apps/camera/files/download']:
            edit(path,'10.16.48.202:38878',endpoint)
        service=layer/"release-service"
        service.mkdir()
        for name in ["f16/release.py","f17/ranges.py"]:
            shutil.copy(source.parents[1]/"ota"/name,service)
        if not exercise:
            edit(service/"release.py","K7TEST1","K7PROD1")
        (layer/'approved-public.sha256').write_text(ledger)
        layer.rename(dest)

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('public',type=Path)
    parser.add_argument('destination',type=Path)
    parser.add_argument('endpoint')
    parser.add_argument('approval')
    args=parser.parse_args()
    provision(args.public,args.destination,args.endpoint,args.approval)
