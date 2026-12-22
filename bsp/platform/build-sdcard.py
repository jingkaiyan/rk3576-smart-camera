#!/usr/bin/env python3
"""Create a standalone SD boot image. This program never opens a real disk."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import uuid

from bsp_fdt import cells, parse
from camera_boot import camera_boot_pair, stage_camera_boot

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--profile', choices=['base', 'media', 'display'], default='base')
parser.add_argument('--qualified-camera-boot-dir', type=Path,
                    help='Install the validated linear and HDR2 FIT pair (display only)')
args = parser.parse_args()
if args.qualified_camera_boot_dir and args.profile != 'display':
    parser.error('--qualified-camera-boot-dir requires --profile display')

SECTOR = 512
ROOT_UUID = 'c57a3576-1116-4b53-8000-1d28000054a9'
project = Path(__file__).resolve().parents[2]
build = project / 'build/bsp-sdk'
artifacts = build / 'artifacts'
output = artifacts / ('sdcard' if args.profile == 'base' else 'sdcard-' + args.profile)
if args.qualified_camera_boot_dir:
    output = artifacts / 'sdcard-display-hdr2'
output.mkdir(exist_ok=True)
rootfs = artifacts / ('rootfs-' + args.profile) / 'rootfs.ext4'
root_start = 0x78000
# Leave room for the backup GPT and round up to a 256 MiB image boundary.
image_alignment = 256 * 1024**2
required_bytes = root_start * SECTOR + rootfs.stat().st_size + 33 * SECTOR
IMAGE_SIZE = max(1024**3, (required_bytes + image_alignment - 1) // image_alignment * image_alignment)
resource_tool = build / 'vendor/u-boot/tools/resource_tool'


def run(*args, **kwargs):
    subprocess.run([str(arg) for arg in args], check=True, **kwargs)


def digest(path):
    with path.open('rb') as stream:
        result = hashlib.sha256()
        while chunk := stream.read(4 * 1024**2):
            result.update(chunk)
    return result.hexdigest()


def patch_root(path):
    original, _ = parse(path.read_bytes())
    args = original['/chosen']['bootargs'].rstrip(b'\0').decode()
    args, count = re.subn(r'\broot=\S+', 'root=PARTUUID=' + ROOT_UUID, args)
    assert count == 1, path
    run('fdtput', '-t', 's', path, '/chosen', 'bootargs', args)
    changed, _ = parse(path.read_bytes())
    expected = {name: dict(props) for name, props in original.items()}
    expected['/chosen']['bootargs'] = args.encode() + b'\0'
    assert changed == expected, path


if args.qualified_camera_boot_dir:
    files, camera_boot_hashes, resource_tree_count = camera_boot_pair(
        project, args.qualified_camera_boot_dir.resolve(), ROOT_UUID, digest)
    rootfs = stage_camera_boot(project, rootfs, output, files, digest)
    boot = files['linear']
else:
    tree = output / 'k7-sd.dtb'
    shutil.copy2(artifacts / 'kernel/k7-imx415-csi3.dtb', tree)
    patch_root(tree)
    resource = output / 'resource.img'
    with tempfile.TemporaryDirectory(prefix='sd-resource-', dir=build) as directory:
        work = Path(directory)
        unpacked = work / 'original'
        run(resource_tool, '--unpack', '--image=' + str(project / 'bsp/platform/resource.img'), unpacked)
        trees = sorted(unpacked.glob('*.dtb'))
        assert trees
        for path in trees:
            patch_root(path)
        files = sorted(unpacked.iterdir(), key=lambda path: (path.name != 'rk-kernel.dtb', path.name))
        run(resource_tool, '--pack', '--image=' + str(resource), '--root=' + str(unpacked), *files)
        verified = work / 'verified'
        run(resource_tool, '--unpack', '--image=' + str(resource), verified)
        assert {path.name for path in verified.iterdir()} == {path.name for path in files}
        for path in files:
            assert path.read_bytes() == (verified / path.name).read_bytes(), path.name
        resource_tree_count = len(trees)

    text = (artifacts / 'kernel/boot.its').read_text()
    sources = {'k7-imx415-csi3.dtb': tree, 'Image': artifacts / 'kernel/Image', 'resource.img': resource}


    def replace_payload(match):
        source = sources[Path(match.group(1)).name]
        return 'data = /incbin/("' + str(source) + '");'


    text, count = re.subn(r'data\s*=\s*/incbin/\("([^"]+)"\);', replace_payload, text)
    assert count == 3
    text = text.replace('K7 trimmed kernel / validated IMX415 CSI3',
                        'K7 standalone SD / ' + args.profile + ' / trimmed kernel')
    its = output / 'boot-sd.its'
    its.write_text(text)
    boot = output / 'boot-sd.img'
    run('mkimage', '-E', '-p', '0x800', '-f', its, boot)
    data = bytearray(boot.read_bytes())
    data.extend(b'\0' * (-len(data) % SECTOR))
    nodes, locations = parse(data)
    offset, length = locations[('/', 'totalsize')]
    assert length == 4
    struct.pack_into('>I', data, offset, len(data))
    nodes, _ = parse(data)
    for name, source in [('fdt', tree), ('kernel', artifacts / 'kernel/Image'), ('resource', resource)]:
        props = nodes['/images/' + name]
        start = cells(props['data-position'])[0]
        size = cells(props['data-size'])[0]
        payload = data[start:start + size]
        assert payload == source.read_bytes(), name
        assert hashlib.sha256(payload).digest() == nodes['/images/' + name + '/hash']['value'], name
    assert len(data) < 64 * 1024**2
    boot.write_bytes(data + b'\0' * (64 * 1024**2 - len(data)))

# Keep the manufacturer's partition offsets, with a different root PARTUUID.
parts = [('uboot', 0x4000, 0x2000), ('misc', 0x6000, 0x2000),
         ('boot', 0x8000, 0x20000), ('recovery', 0x28000, 0x40000),
         ('backup', 0x68000, 0x10000),
         ('rootfs', 0x78000, IMAGE_SIZE // SECTOR - 33 - 0x78000)]
table = 'label: gpt\nunit: sectors\n'
for name, start, size in parts:
    part_uuid = ROOT_UUID if name == 'rootfs' else str(uuid.uuid5(uuid.UUID(ROOT_UUID), name))
    table += f'start={start}, size={size}, type=L, uuid={part_uuid}, name="{name}"\n'
image = output / 'k7-sdcard.img'
with image.open('wb') as stream:
    stream.truncate(IMAGE_SIZE)
run('sfdisk', image, input=table, text=True)
payloads = [
    ('idblock', artifacts / 'uboot/rk3576_idblock_v1.09.108.img', 64 * SECTOR),
    ('uboot', artifacts / 'uboot/uboot.img', 0x4000 * SECTOR),
    ('boot', boot, 0x8000 * SECTOR),
    ('rootfs', rootfs, root_start * SECTOR),
]
assert payloads[0][1].read_bytes()[:4] == b'RKNS', 'Use raw ID block, not USB download loader'
limits = [0x4000 * SECTOR, 0x6000 * SECTOR, 0x28000 * SECTOR,
          IMAGE_SIZE - 33 * SECTOR]
for (name, source, offset), limit in zip(payloads, limits):
    if offset + source.stat().st_size > limit:
        raise ValueError(name + ' payload exceeds its reserved SD partition')
records = {}
with image.open('r+b') as stream:
    for name, source, offset in payloads:
        stream.seek(offset)
        with source.open('rb') as incoming:
            shutil.copyfileobj(incoming, stream, 4 * 1024**2)
        size = source.stat().st_size
        stream.seek(offset)
        actual = hashlib.sha256(stream.read(size)).hexdigest()
        assert actual == digest(source), name
        records[name] = {'offset': offset, 'bytes': size, 'sha256': actual}
run('sfdisk', '--verify', image)
manifest = {'image': image.name, 'profile': args.profile,
            'bytes': IMAGE_SIZE, 'sha256': digest(image),
            'root_partuuid': ROOT_UUID, 'resource_dtbs_verified': resource_tree_count,
            'payloads': records, 'written_to_card': False, 'board_boot_verified': False}
if args.qualified_camera_boot_dir:
    manifest['camera_boot_modes'] = {'default': 'linear', 'staged_fit_sha256': camera_boot_hashes}
(output / 'sdcard-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
print('Standalone SD image built and verified:', image)
