#!/usr/bin/env python3
"""Check actual deployed outputs without mounting, flashing or recording."""
from pathlib import Path
import configparser, hashlib, sys, subprocess, gzip, os, re
from tempfile import TemporaryDirectory

layer=Path(__file__).resolve().parent
sys.path.insert(0,str(layer/'recipes-bsp/k7-fit/files'))
from bsp_fdt import parse, cells
out=Path(sys.argv[1]).resolve()
def check(ok, reason):
    if not ok:
        raise RuntimeError(reason)
def call(*args, **kw):
    return subprocess.check_output(args,**kw)
def digest(path):
    h=hashlib.sha256()
    with path.open("rb") as f:
        for part in iter(lambda:f.read(1048576),b""):
            h.update(part)
    return h.hexdigest()
def cat(path):
    return call("debugfs","-R","cat "+path,root,stderr=subprocess.DEVNULL)

img="rk3576-camera-image-kickpi-k7.rootfs"
root=out/(img+".ext4")
ota=out/"k7-unsigned"
call("e2fsck","-fn",root)
call("sha256sum","-c","SHA256SUMS",cwd=ota)
for name in ("Image","k7-csi3.dtb","rk3576-project-sdk.tar.gz",img+".manifest",img+".spdx.tar.zst",img+".tar.xz"):
    check((out/name).stat().st_size>0,name)
check((out/"uboot.img").stat().st_size==4194304,"bootloader size")
check(b"k7_fhd60 selected" in (out/"Image").read_bytes(),"FHD sensor patch")
version=cat("/etc/k7-version").strip().decode()
release=cat("/etc/k7-release-id").strip()
check(version and release,"missing release")
expected=dict((name,h) for h,name in (s.split() for s in (layer/"inputs.sha256").read_text().splitlines()))
model=cat("/opt/rk3576/models/yolo26n-rk3576-mixed-384-head/model.rknn")
check(hashlib.sha256(model).hexdigest()==expected["model.rknn"],"model mismatch")
check(b"--fps 60" in cat("/opt/rk3576/bin/f12-panel.sh"),"camera rate")
check(b"event=dma_hello_rejected" in cat("/opt/rk3576/bin/dma_capture_service"),"stale capture executable")
panel=cat("/opt/rk3576/bin/k7-panel.sh")
check(re.findall(rb"--camera-profile\s+(\S+)",panel)==[b"1080p60"],"panel DMA profile")
check(b"RKROBOT_UPLINK_SIZE=1080p" in cat("/etc/systemd/system/rk3576-panel.service"),"panel uplink")
for s in ("root/.ssh/authorized_keys","home/jky/.ssh/authorized_keys","data/k7-identity/client.key","data/k7-fhd/tail/state"):
    check(not cat("/"+s),"identity included: "+s)
print("ext4 and release",version,release.decode())
for slot in "ab":
    base=ota/slot
    manifest=configparser.ConfigParser()
    manifest.read(base/"manifest.raucm")
    check(manifest["update"]["version"]==version and manifest["update"]["compatible"]=="kickpi-k7-f13","OTA version")
    check(manifest["bundle"]["format"]=="verity","bundle")
    check(manifest["image.rootfs"]["filename"]=="rootfs.img" and (os.path.samefile(root,base/"rootfs.img") or digest(root)==digest(base/"rootfs.img")),"root mismatch")
    for mode in ("linear","hdr"):
        name=mode+"-"+slot+".img"
        check(manifest["image."+mode]["filename"]==name,name)
        data=(base/name).read_bytes()
        check(len(data)==64*1024**2 and hashlib.sha256(data).hexdigest()==digest(out/name),name)
        nodes,_=parse(data)
        for key in ("kernel","resource","fdt","ramdisk"):
            node=nodes["/images/"+key]
            pos,size=[cells(node[x])[0] for x in ("data-position","data-size")]
            body=data[pos:pos+size]
            check(len(body)==size and hashlib.sha256(body).digest()==nodes["/images/"+key+"/hash"]["value"],name+"/"+key)
            if key=="kernel":
                check(body==(out/"Image").read_bytes(),"kernel")
            if key=="fdt":
                t,_=parse(body)
                sensor=t["/i2c@2acb0000/imx415_3@1a"]
                check(cells(sensor["assigned-clock-rates"])[0]==(24000000 if mode=="linear" else 37125000),name+" clock")
                check((mode=="hdr")==("rockchip,camera-hdr-mode" in sensor),name+" mode")
            if key=="ramdisk":
                init=call("cpio","-i","--to-stdout","init",input=gzip.decompress(body),stderr=subprocess.DEVNULL)
                part={"linear-a":3,"linear-b":10,"hdr-a":12,"hdr-b":13}[mode+"-"+slot]
                check(("slot="+slot+"\n").encode() in init and release in init and ("p%d\" /dev/k7-boot"%part).encode() in init,name+" init")
        print("verified", name)

with TemporaryDirectory(dir=out.parent) as tmp:
    d=Path(tmp)
    call("tar","-xf",out/(img+".tar.xz"),"--no-same-owner","-C",d)
    exe=d/"opt/rk3576/bin"
    targets=re.search(r'^K7_APPS = "(.+)"$',(layer/"recipes-apps/camera/k7-runtime_1.0.bb").read_text(),re.M)[1].split()
    paths=[exe/name for name in targets]+[d/"usr/sbin/k7-probe"]
    plugins=d/"opt/k7-media/lib/gstreamer-1.0"
    paths += [plugins/("libgst"+p+".so") for p in ("rockchipmpp","srt","voaacenc","mpegtsmux","alsa","videoparsersbad")]
    loader=d/"usr/lib/ld-linux-aarch64.so.1"
    libs=":".join(str(d/p) for p in ("opt/k7-media/lib","opt/rk3576/lib","usr/lib"))
    # Resolve absolute links against the unpacked target, never the build host.
    check(re.search(r"^k7-perf \S+ 6\.1\.75-", (out/(img+".manifest")).read_text(), re.M), "perf package")
    for name in ("perf", "addr2line", "objdump", "media-ctl", "v4l2-ctl", "rkmon",
                 "rkcam-memstat", "rkcam-trace", "resource_status", "tailscale"):
        entry=d/"usr/bin"/name
        if entry.is_symlink():
            check(os.readlink(entry)=="/opt/rk3576/bin/"+name, "tool link "+name)
            entry=exe/name
        check(entry.is_file() and os.access(entry, os.X_OK), "missing command "+name)
        check(cat("/"+str(entry.relative_to(d)))==entry.read_bytes(), "tool mismatch "+name)
    private=d/"opt/rk3576/tools/perf"
    for name in ("perf","addr2line","objdump"):
        obj=private/"bin"/name
        resolved=call("qemu-aarch64-static","-L",d,loader,"--library-path",
                      str(private/"lib")+":"+str(d/"usr/lib"),"--list",obj)
        check(b"not found" not in resolved and b"libc.so.6" in resolved, name)
    print("verified ten CLI entries and private perf dependencies")
    required={}
    for obj in paths:
        check(obj.is_file(),obj.name)
        check(hashlib.sha256(cat("/"+str(obj.relative_to(d)))).hexdigest()==digest(obj),obj.name+" tar/ext4")
        info=call("qemu-aarch64-static","-L",d,loader,"--library-path",libs,"--list",obj).decode()
        check("not found" not in info and "libc.so.6" in info,obj.name)
        required[obj.name]=sorted(re.findall(r"^\s*(\S+) => ",info,re.M))
    report=out/"k7-runtime-dependencies.txt"
    report.write_text("".join(n+" "+" ".join(v)+"\n" for n,v in sorted(required.items())))
    print("QEMU AArch64 dependency resolution",len(required),"objects")
print("PASS offline build verification")

