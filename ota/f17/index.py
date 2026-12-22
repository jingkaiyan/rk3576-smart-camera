"""Run on the signing host after F1.6 has built the signed release."""
import hashlib,subprocess,sys
from pathlib import Path
from base64 import b64encode
def build(file):
    chunks=[]
    full=hashlib.sha256()
    with file.open("rb") as f:
        for data in iter(lambda:f.read(4194304),b""):
            chunks.append(hashlib.sha256(data).hexdigest())
            full.update(data)
    if not chunks or len(chunks)>512: raise ValueError("size")
    sha=full.hexdigest()
    header=f"K7CHUNK1 {sha} {file.stat().st_size} 4194304"
    body=("\n".join([header]+chunks)+"\n").encode()
    key=Path.home()/".local/share/k7-f16-lab/manifest.key"
    sig=subprocess.check_output(["openssl","dgst","-sha256","-sign",key],input=body)
    Path(sha+".idx").write_bytes(b64encode(sig)+b"\n"+body)
    print(sha,len(chunks))
if __name__=="__main__":build(Path(sys.argv[1]))
