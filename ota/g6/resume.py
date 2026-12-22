"""QEMU, extracted G6 filesystem. Only the URL of a temporary client copy changes."""
from http.server import HTTPServer, BaseHTTPRequestHandler
import hashlib, pathlib, os, ssl, subprocess, tempfile, threading
P=pathlib.Path
block=4194304
data=os.urandom(2*block+71)
digest=lambda data: hashlib.sha256(data).hexdigest()
sha=digest(data)
requests=[]
fault=False
class Range(BaseHTTPRequestHandler):
    def log_message(self,*args): pass
    def do_GET(self):
        assert self.path.endswith('/v1/bundle/'+sha)
        tag='"'+sha+'"'
        assert self.headers['If-Match']==tag
        offset,end=map(int,self.headers['Range'][6:].split('-'))
        requests.append(offset)
        self.send_response(206)
        self.send_header('Content-Length',str(end-offset+1))
        self.send_header('Content-Range',f'bytes {offset}-{end}/{len(data)}')
        self.send_header('ETag', '"wrong"' if fault else tag)
        self.end_headers()
        self.wfile.write(data[offset:end+1])
out=P('build/g6').resolve()
with tempfile.TemporaryDirectory(dir=out) as tmp:
    os.chdir(tmp)
    subprocess.run(['tar','xf',next((out/'artifacts').glob('*rootfs.tar.xz')),
                   './usr/lib','./usr/sbin/k7-fetch'],check=True)
    for folder in ['etc/k7-release','data/k7-identity']:
        P(folder).mkdir(parents=True,exist_ok=True)
    cert='data/k7-identity/client.crt'
    key='data/k7-identity/client.key'
    subprocess.run(['openssl','req','-x509','-newkey','ec','-pkeyopt','ec_paramgen_curve:P-256',
                    '-nodes','-days','1','-keyout',key,'-out',cert,'-subj','/CN=localhost',
                    '-addext','subjectAltName=IP:127.0.0.1'],check=True)
    P('etc/k7-release/tls.pem').write_bytes(P(cert).read_bytes())
    server=HTTPServer(('127.0.0.1',0),Range)
    context=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert,key)
    context.load_verify_locations(cert)
    context.verify_mode=ssl.CERT_REQUIRED
    server.socket=context.wrap_socket(server.socket,server_side=True)
    threading.Thread(target=server.serve_forever,daemon=True).start()
    exe=P('usr/sbin/k7-fetch').read_bytes()
    original=b'10.16.48.202:38878'
    local=f'127.0.0.1:{server.server_port}'.encode().ljust(len(original),b'/')
    assert exe.count(original)==1 and len(local)==len(original)
    P('test-fetch').write_bytes(exe.replace(original,local))
    P('test-fetch').chmod(0o700)
    P('idx').write_text(f'K7CHUNK1 {sha} {len(data)} {block}\n'+''.join(
        digest(data[i:i+block])+'\n' for i in range(0,len(data),block)))
    def client(rc):
        p=subprocess.run(['qemu-aarch64-static','-L',tmp,'./test-fetch',sha,str(len(data)),'idx'],
                         timeout=30)
        assert p.returncode==rc,p.returncode
    cache=P('candidate.raucb')
    cache.write_bytes(data[:block+11])
    fault=True
    client(76)
    assert cache.read_bytes()==data[:block+11]
    fault=False
    client(0)
    assert requests==[block,block,2*block] and cache.read_bytes()==data
    requests.clear()
    with cache.open('r+b') as f:
        f.write(bytes([data[0]^1]))
    client(0)
    client(0)
    assert requests==[0] and cache.read_bytes()==data
    server.shutdown()
    print("PASS G6 AArch64 download, loopback mTLS, invalid ETag, partial, repair, reuse")
