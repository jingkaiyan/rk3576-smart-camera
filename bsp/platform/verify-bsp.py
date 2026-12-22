#!/usr/bin/env python3
"""Check generated BSP payloads and run architecture-independent smoke tests."""

import hashlib
import json
from pathlib import Path
import subprocess

from bsp_fdt import cells, parse

project = Path(__file__).resolve().parents[2]
build = project / 'build/bsp-sdk'
artifacts = build / 'artifacts'


def verify_fit(path):
    data = path.read_bytes()
    nodes, _ = parse(data)
    checked = []
    for name, props in nodes.items():
        if not name.startswith('/images/') or name.count('/') != 2:
            continue
        start = cells(props['data-position'])[0]
        size = cells(props['data-size'])[0]
        payload = data[start:start + size]
        hashes = [key for key in nodes if key.startswith(name + '/hash')]
        assert hashes, name
        for key in hashes:
            algorithm = nodes[key]['algo'].rstrip(b'\0').decode()
            assert hashlib.new(algorithm, payload).digest() == nodes[key]['value'], key
        checked.append(name)
    assert checked, path
    return checked


def run_program(target, path, *args):
    result = subprocess.run(['qemu-aarch64-static', '-L', str(target),
                             str(target / path), *args], check=True, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
    print(result.stdout.strip())
    return result.stdout.strip()


kernel = artifacts / 'kernel'
release = (kernel / 'kernelrelease').read_text().strip()
config = (kernel / 'kernel.config').read_text().splitlines()
required = ['VIDEO_IMX415', 'VIDEO_ROCKCHIP_CIF', 'VIDEO_ROCKCHIP_ISP_VERSION_V39',
            'ROCKCHIP_MPP_SERVICE', 'ROCKCHIP_MULTI_RGA', 'ROCKCHIP_RKNPU',
            'MALI_BIFROST', 'DRM_ROCKCHIP', 'SND_SOC_ES8323', 'EXT4_FS',
            'DWMAC_ROCKCHIP', 'CPU_FREQ', 'CPU_IDLE', 'HOTPLUG_CPU', 'DEVTMPFS',
            'CGROUPS', 'FHANDLE', 'UNIX', 'EPOLL', 'INOTIFY_USER', 'TIMERFD', 'SIGNALFD', 'AUTOFS_FS']
for name in required:
    assert 'CONFIG_' + name + '=y' in config, name
assert release == '6.1.75-k7-trim1'
assert (kernel / 'boot.img').stat().st_size == 64 * 1024**2
assert (artifacts / 'uboot/uboot.img').stat().st_size <= 4 * 1024**2
checks = {'kernel_fit': verify_fit(kernel / 'boot.img'),
          'uboot_fit': verify_fit(artifacts / 'uboot/uboot.img')}

rootfs = artifacts / 'rootfs-base/rootfs.ext4'
subprocess.run([str(build / 'rootfs-out/host/sbin/e2fsck'), '-fn', str(rootfs)], check=True)
target = build / 'rootfs-out/target'
assert (target / 'lib/modules' / release / 'modules.dep').is_file()
assert (target / 'root/.ssh/authorized_keys').is_file()
assert '-s' in (target / 'etc/systemd/system/dropbear.service.d/10-key-only.conf').read_text()
assert 'DHCP=yes' in (target / 'etc/systemd/network/20-wired.network').read_text()
assert (target / 'sbin/fsck.ext4').exists()
isp_config = Path('etc/systemd/system/rkaiq_3A.service.d/45-rk3576-isp-readback.conf')
assert (target / isp_config).read_bytes() == (project / 'bsp/drivers/45-rk3576-isp-readback.conf').read_bytes()
checks['busybox'] = run_program(target, 'usr/bin/busybox', 'echo', 'ARM64_ROOTFS_OK')
assert checks['busybox'] == 'ARM64_ROOTFS_OK'
checks['systemd'] = run_program(target, 'usr/lib/systemd/systemd', '--version')
checks['alsa'] = run_program(target, 'usr/bin/aplay', '--version')
checks['dropbear'] = run_program(target, 'usr/sbin/dropbear', '-V')
checks['e2fsck'] = run_program(target, 'usr/sbin/e2fsck', '-V')
checks['required_kernel_features'] = required
checks['board_boot_verified'] = False
checks['flashed'] = False
checks['rootfs_profile'] = 'console-driver-base; no multimedia application runtime'

files = {}
for path in [kernel / 'Image', kernel / 'boot.img', kernel / 'k7-imx415-csi3.dtb',
             artifacts / 'uboot/uboot.img', artifacts / 'uboot/rk3576_spl_loader_v1.09.108.bin',
             rootfs, artifacts / 'rootfs-base/rootfs.tar.gz']:
    files[str(path.relative_to(artifacts))] = {
        'bytes': path.stat().st_size,
        'sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
    }
checks['files'] = files
(artifacts / 'verification.json').write_text(json.dumps(checks, indent=2) + '\n')
print('BSP build checks passed; physical K7 boot testing remains separate.')
