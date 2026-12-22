#!/usr/bin/env python3
"""Write and verify an explicitly identified removable USB SD card."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument('--profile', choices=['base', 'media', 'display'], default='base')
parser.add_argument('--artifact-dir', type=Path, help='Use a verified image and manifest in this directory')
parser.add_argument('--device', type=Path, required=True)
parser.add_argument('--expected-serial', required=True)
parser.add_argument('--expected-size', type=int, required=True)
args = parser.parse_args()
project = Path(__file__).resolve().parents[2]
build = project / 'build/bsp-sdk'
output = args.artifact_dir or build / 'artifacts' / ('sdcard' if args.profile == 'base' else 'sdcard-' + args.profile)
manifest = json.loads((output / 'sdcard-manifest.json').read_text())
if manifest.get('profile', 'base') != args.profile:
    raise ValueError('Selected SD image profile does not match its manifest')
image = output / manifest['image']
device = args.device.resolve(strict=True)


def run(*command, **kwargs):
    return subprocess.run([str(item) for item in command], check=True, **kwargs)


def read_json(*command):
    result = run(*command, stdout=subprocess.PIPE, text=True)
    return json.loads(result.stdout)


def nodes(node):
    yield node
    for child in node.get('children', []):
        yield from nodes(child)


def hash_stream(stream, size):
    result = hashlib.sha256()
    remaining = size
    while remaining:
        chunk = stream.read(min(4 * 1024**2, remaining))
        if not chunk:
            raise RuntimeError('Unexpected end of image/card')
        result.update(chunk)
        remaining -= len(chunk)
    return result.hexdigest()


assert os.geteuid() == 0
assert stat.S_ISBLK(device.stat().st_mode)
info = read_json('lsblk', '-J', '-b', '-o', 'PATH,SIZE,TYPE,TRAN,RM,SERIAL,MOUNTPOINTS', device)['blockdevices'][0]
assert info['type'] == 'disk' and info['tran'] == 'usb' and info['rm'] is True, info
assert str(info['serial']) == args.expected_serial, info
assert int(info['size']) == args.expected_size > manifest['bytes'], info
for node in nodes(info):
    assert not any(node.get('mountpoints') or []), node
assert image.stat().st_size == manifest['bytes']
with image.open('rb') as stream:
    assert hash_stream(stream, manifest['bytes']) == manifest['sha256']

evidence = build / 'sd-write-evidence'
evidence.mkdir(exist_ok=True)
(evidence / 'device-before.json').write_text(json.dumps(info, indent=2) + '\n')
with device.open('rb') as stream:
    (evidence / 'first-1MiB-before.bin').write_bytes(stream.read(1024**2))

# Ignore this specific reader in the desktop automounter during partition changes.
rules = Path('/run/udev/rules.d')
rules.mkdir(exist_ok=True)
rule = rules / '99-rk3576-sd-writing.rules'
assert not rule.exists(), 'Inspect previous writer before retrying'
rule.write_text('SUBSYSTEM=="block", ENV{ID_BUS}=="usb", ENV{ID_SERIAL_SHORT}=="'
                + args.expected_serial + '", ENV{UDISKS_IGNORE}="1"\n')
try:
    run('udevadm', 'control', '--reload-rules')
    run('udevadm', 'trigger', '--action=change', '/sys/class/block/' + device.name)
    run('udevadm', 'settle')
    descriptor = os.open(device, os.O_RDWR | os.O_EXCL)
    with os.fdopen(descriptor, 'r+b', buffering=0) as card, image.open('rb') as incoming:
        written = 0
        while chunk := incoming.read(4 * 1024**2):
            view = memoryview(chunk)
            while view:
                count = card.write(view)
                if not count:
                    raise OSError('SD card write made no progress')
                view = view[count:]
            written += len(chunk)
            if written % (64 * 1024**2) == 0:
                print(f'Written {written // 1024**2} MiB', flush=True)
        os.fsync(card.fileno())
    run('blockdev', '--flushbufs', device)
    with device.open('rb', buffering=0) as stream:
        readback_hash = hash_stream(stream, manifest['bytes'])
    assert readback_hash == manifest['sha256'], 'SD readback differs from image'
    print('Full image readback SHA256 matched.', flush=True)

    run('sgdisk', '-e', device)
    run('sfdisk', '--no-reread', '--wipe', 'never', '--wipe-partitions', 'never', '-N', '6', device,
        input=',+\n', text=True)
    run('partprobe', device)
    run('udevadm', 'settle')
    table = read_json('sfdisk', '--json', device)['partitiontable']
    root = table['partitions'][5]
    assert root['uuid'].lower() == manifest['root_partuuid']
    assert root['start'] == 0x78000
    for node in nodes(read_json('lsblk', '-J', '-o', 'NAME,MOUNTPOINTS', device)['blockdevices'][0]):
        assert not any(node.get('mountpoints') or []), 'SD partition was automounted'
    tools = build / 'rootfs-out/host/sbin'
    run(tools / 'e2fsck', '-fn', root['node'])
    run(tools / 'resize2fs', root['node'])
    run(tools / 'e2fsck', '-fn', root['node'])
    run('sfdisk', '--verify', device)
    run('blockdev', '--flushbufs', device)
    record = {'device': str(device), 'profile': args.profile,
              'serial': args.expected_serial, 'card_bytes': args.expected_size,
              'verified_prefix_bytes': manifest['bytes'], 'image_readback_sha256': readback_hash,
              'root_partition': root, 'gpt_verified': True, 'rootfs_checked_after_growth': True,
              'board_boot_verified': False, 'emmc_modified': False,
              'backup_scope': 'first 1MiB metadata only; not a full SD backup'}
    (output / 'card-write-result.json').write_text(json.dumps(record, indent=2) + '\n')
    print('SD card write, readback, GPT relocation and filesystem growth passed.', flush=True)
finally:
    rule.unlink()
    run('udevadm', 'control', '--reload-rules')
