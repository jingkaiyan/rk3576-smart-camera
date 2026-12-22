"""One approved release per process. Local socket carries only the job hash."""
import hashlib,os,socket,sys,subprocess,tempfile,shutil
from pathlib import Path
os.umask(0o077)
base=Path("build/f15").resolve()
keys=Path.home()/".local/share/k7-f15-lab/signer"
rauc=base.parent/"f14/hostbuild/rauc"
job=base/"release"
sock=str(base/"sign.sock")
def digest(path):
    h=hashlib.sha256()
    with path.open('rb') as f:
        for block in iter(lambda:f.read(1048576),b""): h.update(block)
    return h.hexdigest()
names=["rootfs.img","linear-a.img","hdr-a.img"]
def approve(d):
    return hashlib.sha256("".join(digest(d/n) for n in names).encode()).hexdigest()
def sign(approved):
    published=base/"f15-a.raucb"
    if published.exists(): raise FileExistsError(published)
    target=base/"unverified.raucb"
    if target.exists(): raise FileExistsError(target)
    with tempfile.TemporaryDirectory(dir="/dev/shm") as tmp:
        d=Path(tmp)
        for n in names:
            shutil.copyfile(job/n,d/n)
        if approve(d)!=approved: raise ValueError("unapproved contents")
        with (d/"rootfs.img").open("ab") as f:
            f.write(bytes((-f.tell())%4096))
        (d/"manifest.raucm").write_text("""[update]
compatible=kickpi-k7-f13
version=1.5.0
[bundle]
format=verity
[image.rootfs]
filename=rootfs.img
[image.linear]
filename=linear-a.img
[image.hdr]
filename=hdr-a.img
""")
        subprocess.run([rauc,"bundle","--cert="+str(keys/"c.crt"),"--key="+str(keys/"c.key"),
                        "--mksquashfs-args=-comp gzip -processors 3",d,target],check=True)
    subprocess.run([rauc,"info","--conf="+str(base/"verify.conf"),"--keyring="+str(base/"4/ring.pem"),target],check=True)
    target.rename(published)
    return digest(published)
if sys.argv[1]=="digest":
    print(approve(job))
elif sys.argv[1]=="serve":
    approved=sys.argv[2]
    with socket.socket(socket.AF_UNIX) as server:
        server.bind(sock)
        try:
            server.settimeout(120)
            server.listen(1)
            while True:
                conn,_=server.accept()
                with conn:
                    conn.settimeout(3)
                    try: token=conn.recv(65,socket.MSG_WAITALL)
                    except socket.timeout: continue
                    if token!=approved.encode()+b"\n":
                        conn.sendall(b"DENIED")
                        continue
                    result=sign(approved)
                    print("signed",approved,result,flush=True)
                    conn.sendall(result.encode())
                    break
        finally:
            os.unlink(sock)
elif sys.argv[1]=="request":
    with socket.socket(socket.AF_UNIX) as c:
        c.connect(sock)
        c.sendall(sys.argv[2].encode()+b"\n")
        c.shutdown(socket.SHUT_WR)
        answer=c.recv(64,socket.MSG_WAITALL).decode()
        print(answer)
        if len(answer)!=64: sys.exit(1)
else: sys.exit(64)
