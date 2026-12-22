"""Private F1.8 measurement endpoint, only a pinned one-day test peer."""
import ssl,os,time,hashlib,re,threading
from pathlib import Path
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
os.umask(0o077)
full="f4a1c8a4d86c5d0c933408cca7c401e2e40f63f0b7b90e04367c59f7991d505e"
adaptive="f94bc0db69e6d0726b9c50826e3379d0b704b5e0ea0ec0e45d4c14593af54425"
paths={full:Path("../f16/"+full+".raucb"),adaptive:Path("f18-b.raucb")}
for sha,file in paths.items():
    with file.open("rb") as f:
        h=hashlib.sha256()
        for b in iter(lambda:f.read(1048576),b""):h.update(b)
        if h.hexdigest()!=sha:raise ValueError("digest mismatch")
cert=ssl.PEM_cert_to_DER_cert(Path("test.pem").read_text())
lock=threading.Lock()
class Handler(BaseHTTPRequestHandler):
    protocol_version="HTTP/1.1"
    def setup(self):
        self.request.settimeout(30)
        self.request=ctx.wrap_socket(self.request,server_side=True)
        super().setup()
    def log_message(self,*args):pass
    def do_GET(self):
        if self.connection.getpeercert(True)!=cert:return self.send_error(403)
        m=re.fullmatch(r"/(baseline|plain|adapt|retry|warm)/([a-f0-9]{64})",self.path)
        if not m or m[2] not in paths:return self.send_error(404)
        name,sha=m.groups()
        path=paths[sha]
        size=path.stat().st_size
        rng=self.headers.get("Range")
        start,end=0,size-1
        if rng:
            r=re.fullmatch("bytes=([0-9]{1,12})-([0-9]{1,12})",rng)
            if not r:return self.send_error(416)
            start,end=map(int,r.groups())
            if not start<=end<size:return self.send_error(416)
        status=206 if rng else 200
        with lock:
            if name=="retry" and start>0 and not Path("injected").exists():
                Path("injected").touch()
                status=503
        left=0 if status==503 else end-start+1
        self.send_response(status)
        if status==206:self.send_header("Content-Range",f"bytes {start}-{end}/{size}")
        self.send_header("ETag",'"'+sha+'"')
        self.send_header("Content-Length",str(left))
        self.end_headers()
        sent=0
        try:
            with path.open("rb") as f:
                f.seek(start)
                while left:
                    b=f.read(min(left,65536))
                    if not b:raise IOError()
                    self.wfile.write(b)
                    left-=len(b)
                    sent+=len(b)
        finally:
            with lock:
                print(name,status,start,end,sent,time.time(),flush=True)
ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.minimum_version=ssl.TLSVersion.TLSv1_3
ctx.load_cert_chain("../f16/leaf.pem","../f16/server.key")
ctx.load_verify_locations("test.pem")
ctx.verify_mode=ssl.CERT_REQUIRED
ThreadingHTTPServer(("10.16.48.202",38879),Handler).serve_forever()
