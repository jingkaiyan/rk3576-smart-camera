"""Run from Ubuntu project root. Synthetic data only, isolated /run workspace."""
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
from pathlib import Path
from hashlib import sha256
import subprocess as sp, threading, tempfile, shlex, secrets
src=Path("ota/f17")
ssh="ssh -o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=yes -o UserKnownHostsFile=build/f12/test_hosts -o HostKeyAlias=192.168.0.166".split()
host="root@kickpi-k7.local"
block=b'x'*4194304
def digest(b):return sha256(b).hexdigest()
class Mock(BaseHTTPRequestHandler):
    def log_message(self,*args):pass
    def do_GET(self):
        mode=self.server.mode
        total=len(block)+3
        assert self.headers["Range"]=="bytes=4194304-4194306"
        assert self.headers["If-Match"]=='"'+digest(block+b'new')+'"'
        self.send_response(int(mode) if mode.isdigit() else 206)
        self.send_header("ETag",("W/" if mode=="weak" else "")+self.headers["If-Match"])
        self.send_header("Content-Range","bytes 4194304-4194306/"+str(total+(mode=="wrong")))
        self.end_headers()
        self.wfile.write(b'bad' if mode=="damage" else b'new')
def main():
    server=ThreadingHTTPServer(("127.0.0.1",0),Mock)
    threading.Thread(target=server.serve_forever,daemon=True).start()
    port=30000+secrets.randbelow(20000)
    remote="/run/f17/test-"+secrets.token_hex(6)
    conn=ssh+["-o","ExitOnForwardFailure=yes","-R",f"127.0.0.1:{port}:127.0.0.1:{server.server_port}",host]
    with tempfile.TemporaryDirectory(dir="/dev/shm") as t:
        d=Path(t)
        (d/"candidate.raucb").write_bytes(block+b"old")
        new=digest(block+b"new")
        (d/"index").write_text(f"K7CHUNK1 {new} 4194307 4194304\n{digest(block)}\n{digest(b'new')}\n")
        # Only the temporary test binary is pointed at loopback.
        c=(src/"fetch.c").read_text().replace("https://10.16.48.202:38878",f"http://127.0.0.1:{port}")
        (d/"test.c").write_text(c)
        cmd=(src/"build.sh").read_text().replace(str(src/"fetch.c"),str(d/"test.c")).replace('"$out/k7-fetch"',str(d/"test"))
        sp.run(["bash","-ec",cmd],check=True)
        tar=sp.check_output(["tar","cf","-","-C",t,"candidate.raucb","test","index"])
        sp.run(ssh+[host,"mkdir -m700 "+remote+" && cd "+remote+" && tar xf -"],input=tar,check=True)
        try:
            for mode,rc in [("200",76),("412",76),("416",76),("weak",76),("wrong",76),("damage",1),("206",0)]:
                server.mode=mode
                cmd=f"cd {remote} && ./test {new} 4194307 index;echo result=$?;sha256sum candidate.raucb"
                out=sp.check_output(conn+[cmd],text=True,timeout=22)
                expected=new if rc==0 else digest(block+b"old")
                if f"result={rc}\n{expected} " not in out:raise RuntimeError(out)
                print(mode,"OK",flush=True)
        finally:
            sp.run(ssh+[host,f"cd {remote} && rm test candidate.raucb index && rmdir {remote}"],check=True)
            server.shutdown()
if __name__=="__main__":main()
