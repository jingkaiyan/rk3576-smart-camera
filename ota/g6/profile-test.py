"""Call only from the throwaway signing fixture."""
from profile import provision,check
import hashlib, pathlib, shutil,subprocess
P=pathlib.Path
tmp=P.cwd()
check((tmp/'.local/share/k7-f15-lab/issuer/X.crt').is_file(),'missing test fixture')
folder=tmp/'public'
folder.mkdir()
for name in ('identity.pem','policy.pub','1/ring.pem','1/ring.sig'):
    shutil.copy(name,folder)
shutil.copy('.local/share/k7-f15-lab/issuer/X.crt',folder/'tls.pem')
for name in ['manifest','k7-resource']:
    subprocess.run(['openssl','ecparam','-name','prime256v1','-genkey','-noout','-out',name+'.key'],check=True)
    subprocess.run(['openssl','pkey','-in',name+'.key','-pubout','-out',folder/(name+'.pub')],check=True)
endpoint='ota.example.invalid:443'
def approved():
    ledger=''.join(hashlib.sha256(f.read_bytes()).hexdigest()+'  '+f.name+'\n' for f in sorted(folder.iterdir()))
    return hashlib.sha256((endpoint+'\n'+ledger).encode()).hexdigest()
def deny(phrase,exercise=True):
    try:
        provision(folder,tmp/'reject',endpoint,approved(),exercise)
    except ValueError as ex:
        assert phrase in str(ex),ex
        return
    raise AssertionError('wrong profile accepted')
deny('wrong authority',False)
provision(folder,tmp/'layer',endpoint,approved(),True)
assert endpoint in (tmp/'layer/recipes-core/k7-download/files/fetch.c').read_text()
shutil.copy(folder/'manifest.pub',folder/'k7-resource.pub')
deny('separate keys')
shutil.copy('manifest.key',folder/'manifest.pub')
deny('secret')
print("PASS isolated public layer, reject test as production, shared role, secret")
