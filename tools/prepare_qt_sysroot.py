"""Restore verified Qt5 board SDK additions inside this project's build directory."""

from pathlib import Path
import hashlib
import json
import shutil
import tarfile


def unpack(archive_path, destination):
    destination.mkdir(parents=True, exist_ok=True)
    base = destination.resolve()
    with tarfile.open(archive_path) as archive:
        for member in archive.getmembers():
            relative = Path(member.name)
            if relative.is_absolute() or ".." in relative.parts:
                raise ValueError(f"Unsafe archive path: {member.name}")
            target = destination / relative
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            if member.issym():
                link = Path(member.linkname)
                resolved = (target.parent / link).resolve()
                if link.is_absolute() or base not in resolved.parents:
                    raise ValueError(f"Unsafe archive link: {member.name}")
                if target.is_symlink():
                    if target.readlink() != link:
                        raise ValueError(f"Conflicting SDK link: {target}")
                elif not target.exists():
                    target.symlink_to(link)
            elif member.isfile():
                # Only build/sysroot files are replaced. Resolve existing links
                # first so an archive cannot redirect a write outside this SDK.
                if base not in target.resolve().parents:
                    raise ValueError(f"SDK target escapes destination: {target}")
                with archive.extractfile(member) as source, target.open("wb") as output:
                    shutil.copyfileobj(source, output)
            else:
                raise ValueError(f"Unsupported archive member: {member.name}")


def main():
    root = Path(__file__).resolve().parent.parent
    support = root / "third_party/sdk/qt-preview-20261026"
    sysroot = root / "build/k7-sysroot"
    manifest = json.loads((support / "qt-sdk-manifest.json").read_text())
    for entry in manifest["archives"]:
        path = support / entry["name"]
        if hashlib.sha256(path.read_bytes()).hexdigest() != entry["sha256"]:
            raise ValueError(f"SDK checksum mismatch: {path.name}")
    unpack(support / "qt5-headers.tar.gz", sysroot / "usr/include/aarch64-linux-gnu")
    for name in ["qt5-link-libraries.tar.gz", "qt5-transitive-libraries.tar.gz"]:
        unpack(support / name, sysroot / "usr/lib/aarch64-linux-gnu")
    unpack(support / "qt5-bridge-sdk.tar.gz", sysroot)
    libraries = sysroot / "usr/lib/aarch64-linux-gnu"
    names = [
        f"Qt5{x}" for x in ["Core", "Gui", "Qml", "Quick", "Network", "QmlModels", "X11Extras"]
    ]
    names.extend(["gstgl-1.0", "gstvideo-1.0"])
    for name in names:
        link = libraries / f"lib{name}.so"
        if not link.exists():
            suffix = "5" if name.startswith("Qt") else "0"
            link.symlink_to(f"lib{name}.so.{suffix}")
    print("Qt5 ARM64 SDK prepared; system libraries were not changed")


if __name__ == "__main__":
    main()
