"""Run offline on the approved full release. Ship only changed payloads."""
from pathlib import Path
import argparse, hashlib, subprocess, re, os

def main():
    p = argparse.ArgumentParser()
    p.add_argument("source", type=Path)
    p.add_argument("output", type=Path)
    p.add_argument("serial", type=int)
    p.add_argument("abi")
    p.add_argument("key", type=Path)
    p.add_argument("--only", choices=["all","model","app"], default="all")
    a = p.parse_args()
    if not 1 <= a.serial <= 999999999 or not re.fullmatch("[a-f0-9]{64}", a.abi):
        p.error("invalid serial/abi")
    if a.key.stat().st_mode & 0o077:
        p.error("private key permissions")
    os.umask(0o077)
    a.output.mkdir()
    fields = ["K7R1", str(a.serial), "rk3576-yolo26-384-v1", a.abi]
    for name in ("video_ui", "monitor_service", "model.rknn"):
        f = a.source/name
        if f.is_symlink() or not 0 < f.stat().st_size <= 12*1024*1024:
            p.error(name)
        data = f.read_bytes()
        kind = "model" if name.endswith(".rknn") else "app"
        if kind == "app" and (data[:6] != b"\x7fELF\x02\x01" or data[18:20] != b"\xb7\0"):
            p.error("need arm64 ELF")
        fields.append(hashlib.sha256(data).hexdigest())
        if a.only in ("all",kind):
            (a.output/name).write_bytes(data)
    m = a.output/"manifest"
    m.write_text(" ".join(fields)+"\n", encoding="ascii")
    subprocess.run(["openssl","dgst","-sha256","-sign",a.key,"-out",a.output/"manifest.sig",m],check=True)

if __name__ == "__main__":
    main()
