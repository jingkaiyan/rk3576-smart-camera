"""Add authenticated downloads to the F1.6 control plane."""
import hashlib,os,re,ssl
from pathlib import Path
from release import Store,Handler,LimitedServer,bucket,manifest,MODEL,HEX

def permitted(db,device,sha):
    row=db.execute("""SELECT r.data,r.pct FROM releases r JOIN current c USING(sha)
        JOIN offers o USING(sha) JOIN devices d ON d.id=o.device
        WHERE r.sha=? AND d.id=? AND d.enabled=1 AND d.model=?
        AND r.paused=0 AND o.result IS NULL""",(sha,device,MODEL)).fetchone()
    if not row or bucket(device,sha)>=row[1]:return None
    digest,_,_,size=manifest(row[0])
    return size if digest==sha else None

def interval(value,size):
    if value is None:return 200,0,size-1
    m=re.fullmatch(r"bytes=([0-9]{1,12})-([0-9]{0,12})",value)
    if m:
        a=int(m[1])
        b=min(int(m[2]),size-1) if m[2] else size-1
        if a<=b:return 206,a,b
    return 416,0,-1

class Downloads(Handler):
    def do_GET(self):
        m=re.fullmatch(r"/v1/(index|bundle)/("+HEX+")",self.path)
        if not m:return self.send_error(404)
        kind,sha=m.groups()
        device=hashlib.sha256(self.connection.getpeercert(True)).hexdigest()
        db=Store().db
        try:
            size=permitted(db,device,sha)
        except Exception:
            return self.send_error(503)
        finally:db.close()
        if not size:return self.send_error(403)
        idx=kind=="index"
        try:f=Path(sha+(".idx" if idx else ".raucb")).open("rb")
        except OSError:return self.send_error(503)
        with f:
            actual=os.fstat(f.fileno()).st_size
            if idx:
                if actual>40000:return self.send_error(503)
                size=actual
                tag=hashlib.sha256(f.read()).hexdigest()
            else:
                if actual!=size:return self.send_error(503)
                tag=sha
            etag='"'+tag+'"'
            if self.headers.get_all("If-Match",[etag])!=[etag]:
                return self.send_error(412)
            rng=self.headers.get("Range")
            if self.headers.get("If-Range",etag)!=etag:rng=None
            status,a,b=interval(rng,size)
            self.send_response(status)
            self.send_header("ETag",etag)
            self.send_header("Content-Type","application/octet-stream")
            self.send_header("Cache-Control","private, no-store, no-transform")
            self.send_header("Accept-Ranges","bytes")
            if status!=200:
                span="*" if status==416 else f"{a}-{b}"
                self.send_header("Content-Range",f"bytes {span}/{size}")
            left=b-a+1
            self.send_header("Content-Length",str(left))
            self.end_headers()
            f.seek(a)
            while left:
                buf=f.read(min(left,65536))
                if not buf:break
                self.wfile.write(buf)
                left-=len(buf)

if __name__=="__main__":
    os.umask(0o077)
    ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version=ssl.TLSVersion.TLSv1_3
    ctx.load_cert_chain("leaf.pem","server.key")
    ctx.load_verify_locations("identity.pem")
    ctx.verify_mode=ssl.CERT_REQUIRED
    server=LimitedServer(("10.16.48.202",38878),Downloads)
    server.ctx=ctx
    server.serve_forever()
