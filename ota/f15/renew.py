"""Renew the lab's current single-root CRL without losing revoked serials."""
from pathlib import Path as P
import datetime as dt
from cryptography import x509
from cryptography.hazmat.primitives import serialization as s, hashes
from cryptography.hazmat.primitives.asymmetric import ec
pem=s.Encoding.PEM
def key(name):
    return s.load_pem_private_key(P("/issuer/"+name+".key").read_bytes(),None)
policy=key("policy")
root=key("B")
ca=P("/issuer/B.crt").read_bytes()
body=P("/in/ring.pem").read_bytes()
policy.public_key().verify(P("/in/ring.sig").read_bytes(),body,ec.ECDSA(hashes.SHA256()))
epoch=int(body.splitlines()[0].split()[2])
prefix=f"# k7-test {epoch}\n".encode()+ca
if not body.startswith(prefix) or body.count(b"BEGIN X509 CRL")!=1:raise ValueError("wrong policy")
old=x509.load_pem_x509_crl(body[len(prefix):])
if not old.is_signature_valid(root.public_key()):raise ValueError("wrong issuer")
now=dt.datetime.utcnow()
builder=(x509.CertificateRevocationListBuilder().issuer_name(old.issuer)
        .last_update(now-dt.timedelta(minutes=5)).next_update(now+dt.timedelta(days=30))
        .add_extension(x509.CRLNumber(epoch+1),False))
for revoked in old:builder=builder.add_revoked_certificate(revoked)
body=f"# k7-test {epoch+1}\n".encode()+ca+builder.sign(root,hashes.SHA256()).public_bytes(pem)
P("/out/ring.pem").write_bytes(body)
P("/out/ring.sig").write_bytes(policy.sign(body,ec.ECDSA(hashes.SHA256())))
