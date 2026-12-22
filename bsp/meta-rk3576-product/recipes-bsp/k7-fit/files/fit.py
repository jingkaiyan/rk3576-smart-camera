#!/usr/bin/env python3
"""Add a root-selector initramfs while retaining every current K7 FIT payload."""
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import sys

project = Path(__file__).resolve().parent
from bsp_fdt import cells, parse
output=Path(sys.argv[1]).resolve()
initrd=Path(sys.argv[2]).resolve()
assert initrd.is_file()
text = (project / "boot.its").read_text()
for key, name in (("@DEVICE_TREE@", "fdt"), ("@KERNEL@", "kernel"), ("@RESOURCE@", "resource")):
    text = text.replace(key, str(output / name))
ramdisk = """
        ramdisk {
            data = /incbin/("%s");
            type = "ramdisk"; arch = "arm64"; os = "linux";
            compression = "none"; load = <0xffffff02>;
            hash { algo = "sha256"; };
        };
""" % initrd
text = text.replace("    configurations {", "    configurations {")
# Insert a sibling inside the images node, immediately before configurations.
before, after = text.split("    configurations {", 1)
pos = before.rfind("    };")
text = before[:pos] + ramdisk + before[pos:] + "    configurations {" + after
text = text.replace('kernel = "kernel";', 'kernel = "kernel"; ramdisk = "ramdisk";')
text = text.replace('sign-images = "fdt", "kernel", "multi";', 'sign-images = "fdt", "kernel", "multi", "ramdisk";')
its = output / "boot.its"
its.write_text(text)
boot = output / "boot.img"
subprocess.run(["mkimage", "-E", "-p", "0x800", "-f", str(its), str(boot)], check=True, stdout=subprocess.DEVNULL)
data = bytearray(boot.read_bytes())
data.extend(b"\0" * (-len(data) % 512))
_, locations = parse(data)
offset, size = locations[("/", "totalsize")]
assert size == 4
struct.pack_into(">I", data, offset, len(data))
verified, _ = parse(data)
for name, source in (("fdt", output/"fdt"), ("kernel", output/"kernel"), ("resource", output/"resource"), ("ramdisk", initrd)):
    node = verified["/images/" + name]
    pos, size = cells(node["data-position"])[0], cells(node["data-size"])[0]
    assert data[pos:pos + size] == source.read_bytes()
assert len(data) < 64 * 1024**2
boot.write_bytes(data + b"\0" * (64 * 1024**2 - len(data)))
print(boot, hashlib.sha256(boot.read_bytes()).hexdigest())
