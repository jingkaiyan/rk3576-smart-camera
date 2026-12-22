"""Isolated test issuer. Never feed credentials from production to this fixture."""
from pathlib import Path
import os,datetime as dt,sys,hashlib
from cryptography import x509 as x
from cryptography.hazmat.primitives import hashes,serialization as s
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import NameOID,ExtendedKeyUsageOID as EK
os.umask(0o077)
out=Path(sys.argv[1]).resolve()
vault=Path.home()/".local/share/k7-f15-lab"
offline=vault/"issuer"
sign=vault/"signer"
now=dt.datetime.utcnow()
day=dt.timedelta(days=1)
pem=s.Encoding.PEM
def generate(folder,name):
    key=ec.generate_private_key(ec.SECP256R1())
    with (folder/(name+".key")).open("xb") as f:
        f.write(key.private_bytes(pem,s.PrivateFormat.PKCS8,s.NoEncryption()))
    return key
def cn(name):
    return x.Name([x.NameAttribute(NameOID.COMMON_NAME,name)])
def cert(name,key,issuer=None,usage=None):
    subject=cn(name)
    ca=issuer is None
    parent,priv=(subject,key) if ca else (issuer[0].subject,issuer[1])
    pub=key.public_key() if ca else key
    builder=(x.CertificateBuilder().subject_name(subject).issuer_name(parent)
        .serial_number(x.random_serial_number()).public_key(pub)
        .not_valid_before(now-day).not_valid_after(now+day*(365 if ca else 60))
        .add_extension(x.BasicConstraints(ca,0 if ca else None),critical=True)
        .add_extension(x.KeyUsage(not ca,False,False,False,False,ca,ca,False,False),True)
        .add_extension(x.SubjectKeyIdentifier.from_public_key(pub),False)
        .add_extension(x.AuthorityKeyIdentifier.from_issuer_public_key(priv.public_key()),False))
    if usage: builder=builder.add_extension(x.ExtendedKeyUsage([usage]),True)
    return builder.sign(priv,hashes.SHA256())
def root(name):
    key=generate(offline,name)
    return cert("K7 TEST "+name,key),key
csr=x.load_pem_x509_csr((out/"device.csr").read_bytes())
pub=csr.public_key()
ident=hashlib.sha256(pub.public_bytes(s.Encoding.DER,s.PublicFormat.SubjectPublicKeyInfo)).hexdigest()[:32]
if not csr.is_signature_valid or csr.subject!=cn("k7-"+ident):
    raise ValueError("invalid device request")
offline.mkdir(mode=0o700,parents=True)
sign.mkdir(mode=0o700)
policy=generate(offline,"policy")
(out/"policy.pub").write_bytes(policy.public_key().public_bytes(pem,s.PublicFormat.SubjectPublicKeyInfo))
identity=root("identity")
(out/"identity.pem").write_bytes(identity[0].public_bytes(pem))
(out/"client.crt").write_bytes(cert("k7-"+ident,pub,identity,EK.CLIENT_AUTH).public_bytes(pem))
roots={n:root(n) for n in "ABX"}
issued={}
for label,ca in zip("abcx","ABBX"):
    key=generate(sign,label)
    issued[label]=cert("K7 TEST release",key.public_key(),roots[ca],EK.CODE_SIGNING)
    (sign/(label+".crt")).write_bytes(issued[label].public_bytes(pem))
for epoch,active in enumerate(("A","AB","AB","B"),1):
    body=f"# k7-test {epoch}\n".encode()
    for name in active:
        issuer,key=roots[name]
        crl=(x.CertificateRevocationListBuilder().issuer_name(issuer.subject)
             .last_update(now-day).next_update(now+day*30)
             .add_extension(x.CRLNumber(epoch),False))
        if epoch>=3:
            for label in ("a" if name=="A" else "b"):
                item=(x.RevokedCertificateBuilder().serial_number(issued[label].serial_number)
                      .revocation_date(now).build())
                crl=crl.add_revoked_certificate(item)
        body+=issuer.public_bytes(pem)+crl.sign(key,hashes.SHA256()).public_bytes(pem)
    d=out/str(epoch)
    d.mkdir()
    (d/"ring.pem").write_bytes(body)
    (d/"ring.sig").write_bytes(policy.sign(body,ec.ECDSA(hashes.SHA256())))
for name,(issuer,_) in roots.items():
    (offline/(name+".crt")).write_bytes(issuer.public_bytes(pem))
