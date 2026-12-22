#!/usr/bin/env python3
"""Package the trimmed kernel with the previously validated K7 device tree."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import re
import struct
import subprocess

from bsp_fdt import cells, parse

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--profile', choices=['product', 'trace'], default='product')
args = parser.parse_args()

project = Path(__file__).resolve().parents[2]
build = project / 'build/bsp-sdk'
output = build / 'artifacts' / ('kernel' if args.profile == 'product' else 'kernel-trace-image')
validated = project / 'bsp/drivers/validated-k7.dtb'

tree = output / 'k7-imx415-csi3.dtb'
if args.profile == 'trace':
    sd = build / 'artifacts/sdcard-display'
    shutil.copyfile(sd / 'k7-sd.dtb', tree)
else:
    with (build / 'logs/dtc.log').open('w') as log:
        subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', '-o', str(tree),
                        str(project / 'bsp/drivers/rk3576-k7-imx415.dts')], stderr=log, check=True)
nodes, _ = parse(tree.read_bytes())
expected, _ = parse(validated.read_bytes())
if args.profile == 'trace':
    bootargs = expected['/chosen']['bootargs'].rstrip(b'\0').decode()
    bootargs, changed = re.subn(r'\broot=\S+',
        'root=PARTUUID=c57a3576-1116-4b53-8000-1d28000054a9', bootargs)
    assert changed == 1
    expected['/chosen']['bootargs'] = bootargs.encode() + b'\0'
assert nodes == expected, 'Compiled DTB differs from the validated source'
running, _ = parse((build / 'running-k7.dtb').read_bytes())
for path in set(nodes) | set(running):
    if path in ('/chosen', '/memory'):
        continue
    assert path in nodes and path in running, path
    for key in set(nodes[path]) | set(running[path]):
        if key != 'local-mac-address':
            assert nodes[path].get(key) == running[path].get(key), (path, key)

resource = project / 'bsp/platform/resource.img'
if args.profile == 'trace':
    resource = sd / 'resource.img'
shutil.copyfile(resource, output / 'resource.img')
text = (project / 'bsp/platform/boot.its').read_text()
replacements = {
    '@DEVICE_TREE@': tree,
    '@KERNEL@': output / 'Image',
    '@RESOURCE@': output / 'resource.img',
}
if args.profile == 'trace':
    text = (sd / 'boot-sd.its').read_text()
    text = text.replace('K7 standalone SD / display / trimmed kernel',
                        'K7 SD / frame-stage diagnostic kernel')
    replacements = {
        str(sd / 'k7-sd.dtb'): tree,
        str(build / 'artifacts/kernel/Image'): output / 'Image',
        str(sd / 'resource.img'): output / 'resource.img',
    }
for old, new in replacements.items():
    assert old in text, old
    text = text.replace(old, str(new))
its = output / 'boot.its'
its.write_text(text)
fit = output / 'boot-fit.img'
subprocess.run(['mkimage', '-E', '-p', '0x800', '-f', str(its), str(fit)], check=True)
data = bytearray(fit.read_bytes())
data.extend(b'\0' * (-len(data) % 512))
nodes, locations = parse(data)
offset, length = locations[('/', 'totalsize')]
assert length == 4
struct.pack_into('>I', data, offset, len(data))
fit.write_bytes(data)
nodes, _ = parse(data)
for name, path in [('fdt', tree), ('kernel', output / 'Image'), ('resource', output / 'resource.img')]:
    node = nodes['/images/' + name]
    start = cells(node['data-position'])[0]
    size = cells(node['data-size'])[0]
    payload = data[start:start + size]
    assert payload == path.read_bytes(), name
    assert hashlib.sha256(payload).digest() == nodes['/images/' + name + '/hash']['value'], name
assert len(data) < 64 * 1024**2
(output / 'boot.img').write_bytes(data + b'\0' * (64 * 1024**2 - len(data)))
record = {
    'profile': args.profile,
    'sd_root': args.profile == 'trace',
    'kernelrelease': (output / 'kernelrelease').read_text().strip(),
    'fit_payload_hashes_verified': True,
    'dtb_matches_running_board_except_boot_fixups': True,
    'secure_boot_signed': False,
    'flashed': False,
    'board_boot_verified': False,
    'files': {p.name: {'bytes': p.stat().st_size, 'sha256': hashlib.sha256(p.read_bytes()).hexdigest()}
              for p in (output / 'Image', tree, fit, output / 'boot.img')},
}
(output / 'manifest.json').write_text(json.dumps(record, indent=2) + '\n')
print('Boot partition packaged; all payload hashes verified. Not flashed.')
