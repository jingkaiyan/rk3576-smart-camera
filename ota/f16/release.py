"""K7 test channel. Run admin commands locally in the service directory."""
from cryptography.hazmat.backends import default_backend
import base64,hashlib,http.server,os,re,sqlite3,ssl,sys,time
from pathlib import Path
from cryptography.hazmat.primitives import hashes,serialization
from cryptography.hazmat.primitives.asymmetric import ec

MODEL="kickpi-k7-f13"
HEX=r"[a-f0-9]{64}"
def version(v):
    if not re.fullmatch(r"(?:0|[1-9][0-9]{0,3})(?:\.(?:0|[1-9][0-9]{0,3})){2}",v):
        raise ValueError("version")
    return tuple(map(int,v.split(".")))

def manifest(data):
    body,sig,end=data.split(b"\n")
    if end or len(data)>4096: raise ValueError("format")
    pub=serialization.load_pem_public_key(Path("manifest.pub").read_bytes(),default_backend())
    pub.verify(base64.b64decode(sig,validate=True),body+b"\n",ec.ECDSA(hashes.SHA256()))
    fmt,model,ch,slot,v,size,sha,start,expiry=body.decode("ascii").split(" ")
    if (fmt,model,ch)!=("K7TEST1",MODEL,"stable") or slot not in ("A","B"):
        raise ValueError("model")
    if not 0<int(size)<=2147483647 or not re.fullmatch(HEX,sha):raise ValueError("artifact")
    if not int(start)<=time.time()<int(expiry)<=int(start)+604800:raise ValueError("expired")
    return sha,slot,version(v),int(size)

def bucket(device,sha):
    return int(hashlib.sha256((device+sha).encode()).hexdigest(),16)%100

class Store:
    def __init__(self,name="state.db"):
        self.db=sqlite3.connect(name,timeout=5)
        self.db.executescript("""
          CREATE TABLE IF NOT EXISTS devices(id TEXT PRIMARY KEY,model TEXT,enabled INTEGER);
          CREATE TABLE IF NOT EXISTS releases(sha TEXT PRIMARY KEY,data BLOB,pct INTEGER,lim INTEGER,paused INTEGER);
          CREATE TABLE IF NOT EXISTS current(id INTEGER PRIMARY KEY,sha TEXT);
          CREATE TABLE IF NOT EXISTS offers(sha TEXT,device TEXT,result TEXT,PRIMARY KEY(sha,device));
          CREATE TABLE IF NOT EXISTS audit(ts INTEGER,action TEXT,sha TEXT,who TEXT);
        """)
    def audit(self,action,sha,who="operator"):
        self.db.execute("INSERT INTO audit VALUES(?,?,?,?)",(int(time.time()),action,sha,who))
    def admin(self,op,*args):
        db=self.db
        with db:
            db.execute("BEGIN IMMEDIATE")
            if op in ("enable","disable"):
                device,=args
                if not re.fullmatch(HEX,device): raise ValueError("id")
                db.execute("INSERT OR REPLACE INTO devices VALUES(?,?,?)",(device,MODEL,int(op=="enable")))
                self.audit(op,"",device)
                return
            if op in ("publish","refresh"):
                file,pct,limit=args
                data=Path(file).read_bytes()
                sha,slot,v,size=manifest(data)
                if not 0<=int(pct)<=100 or int(limit)<1: raise ValueError("limits")
                artifact=Path(sha+".raucb")
                h=hashlib.sha256()
                with artifact.open("rb") as f:
                    for block in iter(lambda:f.read(1048576),b""):h.update(block)
                if artifact.stat().st_size!=size or h.hexdigest()!=sha: raise ValueError("artifact")
                if op=="refresh":
                    if not db.execute("UPDATE releases SET data=? WHERE sha=?",(data,sha)).rowcount:
                        raise ValueError("missing release")
                    self.audit("refresh",sha)
                    return
                db.execute("INSERT INTO releases VALUES(?,?,?,?,0)",(sha,data,int(pct),int(limit)))
                # A and B packages for one campaign must coexist. Retire the legacy
                # singleton and any older campaign in the same transaction.
                dest=2 if slot=="A" else 3
                for rid,prev in db.execute("SELECT id,data FROM current JOIN releases USING(sha)").fetchall():
                    if rid==1 or prev.split()[4]!=data.split()[4]:
                        db.execute("DELETE FROM current WHERE id=?",(rid,))
                db.execute("INSERT OR REPLACE INTO current VALUES(?,?)",(dest,sha))
                self.audit("publish "+pct+" "+limit,sha)
                return
            sha=args[0]
            if op=="percent" and 0<=int(args[1])<=100:
                cur=db.execute("UPDATE releases SET pct=? WHERE sha=?",(int(args[1]),sha))
            elif op in ("pause","resume"):
                cur=db.execute("UPDATE releases SET paused=? WHERE sha=?",(int(op=="pause"),sha))
            else:raise ValueError("admin command")
            if not cur.rowcount:raise ValueError("unknown release")
            self.audit(" ".join([op]+list(args[1:])),sha)

    def api(self,device,path,text):
        db=self.db
        with db:
            db.execute("BEGIN IMMEDIATE")
            if not db.execute("SELECT 1 FROM devices WHERE id=? AND model=? AND enabled=1",(device,MODEL)).fetchone():
                return 403,b""
            if path=="/v1/result":
                sha,result=text.split(" ")
                if result not in ("install_failed","verify_failed","rollback","confirmed"):return 400,b""
                row=db.execute("SELECT result FROM offers WHERE sha=? AND device=?",(sha,device)).fetchone()
                if not row or row[0] not in (None,result):return 409,b""
                if row[0] is None:
                    db.execute("UPDATE offers SET result=? WHERE sha=? AND device=?",(result,sha,device))
                    self.audit(result,sha,device)
                    if result!="confirmed":
                        n=db.execute("SELECT count(*) FROM offers WHERE sha=? AND result!='confirmed'",(sha,)).fetchone()[0]
                        if db.execute("UPDATE releases SET paused=1 WHERE sha=? AND lim<=? AND paused=0",(sha,n)).rowcount:
                            self.audit("auto-pause",sha)
                return 204,b""
            if path!="/v1/check":return 404,b""
            model,ch,slot,v=text.split(" ")
            if (model,ch)!=(MODEL,"stable") or slot not in ("A","B"):return 409,b""
            current=version(v)
            row=db.execute("SELECT data,pct FROM releases JOIN current USING(sha) WHERE paused=0 AND id IN (1,?) ORDER BY id DESC LIMIT 1",
                           (3 if slot=="A" else 2,)).fetchone()
            if not row:return 204,b""
            data,pct=row
            sha,target,new,_=manifest(data)
            if target==slot or current>=new or bucket(device,sha)>=pct:return 204,b""
            db.execute("INSERT OR IGNORE INTO offers VALUES(?,?,NULL)",(sha,device))
            if db.execute("SELECT result FROM offers WHERE sha=? AND device=?",(sha,device)).fetchone()[0]:
                return 204,b""
            return 200,data

import threading
class LimitedServer(http.server.ThreadingHTTPServer):
    workers=threading.BoundedSemaphore(12)
    def process_request(self,request,addr):
        if not self.workers.acquire(False):
            self.shutdown_request(request)
            return
        try: super().process_request(request,addr)
        except Exception:
            self.workers.release()
            raise
    def process_request_thread(self,*args):
        try: super().process_request_thread(*args)
        finally: self.workers.release()
    def handle_error(self,request,addr):
        if not isinstance(sys.exc_info()[1],(ssl.SSLError,TimeoutError,ConnectionError)):
            super().handle_error(request,addr)

class Handler(http.server.BaseHTTPRequestHandler):
    def setup(self):
        self.request.settimeout(6)
        self.request=self.server.ctx.wrap_socket(self.request,server_side=True)
        super().setup()
    def do_POST(self):
        db=Store()
        try:
            n=int(self.headers.get("Content-Length","0"))
            if not 0<n<=256 or self.headers.get("Transfer-Encoding"):raise ValueError()
            text=self.rfile.read(n).decode("ascii")
            if not re.fullmatch("[A-Za-z0-9._ -]+",text):raise ValueError()
            device=hashlib.sha256(self.connection.getpeercert(True)).hexdigest()
            status,data=db.api(device,self.path,text)
        except ValueError:
            status,data=400,b""
        except Exception:
            status,data=503,b""
        finally:
            db.db.close()
        self.send_response(status)
        self.send_header("Cache-Control","no-store")
        if status!=204:self.send_header("Content-Length",str(len(data)))
        self.end_headers()
        if data:self.wfile.write(data)
    def log_message(self,*args):pass

if __name__=="__main__":
    os.umask(0o077)
    if sys.argv[1]=="serve":
        ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version=ssl.TLSVersion.TLSv1_3
        ctx.load_cert_chain("leaf.pem","server.key")
        ctx.load_verify_locations("identity.pem")
        ctx.verify_mode=ssl.CERT_REQUIRED
        server=LimitedServer(("10.16.48.202",38878),Handler)
        server.ctx=ctx
        server.serve_forever()
    else: Store().admin(*sys.argv[1:])

