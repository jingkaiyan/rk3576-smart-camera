#!/usr/bin/env python3
"""Normalize CRLF build text in an already extracted, isolated kernel copy."""

import argparse
import hashlib
import json
from pathlib import Path

SUFFIXES = {".c", ".h", ".S", ".s", ".sh", ".py", ".pl", ".awk", ".mk",
            ".config", ".cfg", ".dts", ".dtsi", ".lds", ".l", ".y", ".tbl",
            ".asn1", ".sed", ".in", ".bc", ".inc"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--manifest", type=Path, required=True)
    args = parser.parse_args()
    root = args.kernel.resolve(strict=True)
    if not (root / "drivers/media/i2c/imx415.c").is_file() or not (root / "Kconfig").is_file():
        parser.error("expected a complete extracted kernel tree")
    if args.manifest.exists():
        parser.error("manifest already exists; preserve prior evidence")
    changes = []
    for path in sorted(root.rglob("*")):
        if path.is_symlink() or not path.is_file():
            continue
        selected = (path.suffix in SUFFIXES
                    or path.name.startswith(("Makefile", "Kconfig", "Kbuild"))
                    or path.name in {"cpucaps", "sysreg", "defconfig"}
                    or path.name.endswith("_defconfig"))
        if not selected:
            with path.open("rb") as stream:
                selected = stream.read(2) == b"#!"
        if not selected:
            continue
        raw = path.read_bytes()
        if b"\x00" in raw or b"\r\n" not in raw:
            continue
        normalized = raw.replace(b"\r\n", b"\n")
        changes.append({"path": path.relative_to(root).as_posix(),
                        "before_sha256": hashlib.sha256(raw).hexdigest(),
                        "after_sha256": hashlib.sha256(normalized).hexdigest()})
        path.write_bytes(normalized)
    args.manifest.parent.mkdir(parents=True, exist_ok=True)
    with args.manifest.open("x", encoding="utf-8") as stream:
        json.dump({"kernel": str(root), "changed_files": changes}, stream, indent=2)
        stream.write("\n")
    print(f"Normalized {len(changes)} build-text files; binary files and symlinks unchanged.")


if __name__ == "__main__":
    main()
