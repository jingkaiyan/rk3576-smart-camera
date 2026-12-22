# Build two independent input directories, never invoke signing from BitBake.
python do_image_complete:append() {
    from pathlib import Path
    import os, shutil, hashlib
    dst = Path(d.getVar("IMGDEPLOYDIR"))
    src = Path(d.getVar("DEPLOY_DIR_IMAGE"))
    root = dst / (d.getVar("IMAGE_NAME") + ".ext4")
    out = dst / "k7-unsigned"
    out.mkdir(exist_ok=True)
    sums = []
    for slot in ("a", "b"):
        base = out / slot
        base.mkdir(exist_ok=True)
        for name in ("rootfs.img", "linear-" + slot + ".img", "hdr-" + slot + ".img"):
            f = base / name
            if f.exists():
                f.unlink()
            if name == "rootfs.img":
                if root.stat().st_size % 4096 or root.stat().st_size > 5*1024**3:
                    bb.fatal("Invalid root filesystem size for K7")
                os.link(root, f)
            else:
                if (src / name).stat().st_size != 64*1024**2:
                    bb.fatal("Invalid FIT size")
                shutil.copyfile(src / name, f)
        manifest = "[update]\ncompatible=kickpi-k7-f13\nversion=" + d.getVar("K7_VERSION") + "\n[bundle]\nformat=verity\n[image.rootfs]\nfilename=rootfs.img\n[image.linear]\nfilename=linear-%s.img\n[image.hdr]\nfilename=hdr-%s.img\n" % (slot,slot)
        (base / "manifest.raucm").write_text(manifest)
        for f in sorted(base.iterdir()):
            h = hashlib.sha256()
            with f.open("rb") as stream:
                for part in iter(lambda: stream.read(1024*1024), b""):
                    h.update(part)
            sums.append(h.hexdigest()+"  "+slot+"/"+f.name+"\n")
    (out / "SHA256SUMS").write_text("".join(sums))
}

