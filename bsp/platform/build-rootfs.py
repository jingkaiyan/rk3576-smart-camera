#!/usr/bin/env python3
"""Build a K7 base or multimedia image without flashing the board."""

import argparse
import crypt
import hashlib
import json
from pathlib import Path
import secrets
import shutil
import subprocess

from camera_iq import install_camera_iq

def install_camera_ai(project: Path, target: Path):
    runtime = project / 'third_party/sdk/rknn-2.3.2'
    model = project / 'models/yolo26n-rk3576-mixed-384-head'
    assets = [(runtime / 'lib/librknnrt.so', runtime / 'provenance.json'),
              (model / 'model.rknn', model / 'manifest.json')]
    # Verify the complete pair before writing either artifact into the image.
    for artifact, manifest in assets:
        expected = json.loads(manifest.read_text())['sha256']
        if hashlib.sha256(artifact.read_bytes()).hexdigest() != expected:
            raise RuntimeError(f'Camera AI artifact hash mismatch: {artifact}')
    library = target / 'usr/lib/librknnrt.so'
    library.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(assets[0][0], library)
    destination = target / 'opt/rk3576/models' / model.name
    destination.mkdir(parents=True, exist_ok=True)
    for name in ('model.rknn', 'manifest.json'):
        shutil.copy2(model / name, destination / name)
    shutil.copy2(runtime / 'provenance.json', destination / 'runtime-provenance.json')


parser = argparse.ArgumentParser()
parser.add_argument('--public-key', type=Path, default=Path.home() / '.ssh/id_rsa.pub')
parser.add_argument('--profile', choices=['base', 'media', 'display'], default='base')
args = parser.parse_args()

original_project = Path(__file__).resolve().parents[2]
# pkgconf escapes non-ASCII paths. Use a bind mount so all data stays in the project.
project = Path('/srv/rk3576')
if not project.samefile(original_project):
    raise RuntimeError('/srv/rk3576 must be the configured project bind mount')
support = project / 'bsp/platform'
build = project / 'build/bsp-sdk'
overlay = support / 'rootfs-overlay'
resolved = build / ('k7-' + args.profile + '.resolved_defconfig')
source = build / 'vendor/buildroot'
output = build / ('rootfs-out' if args.profile == 'base' else 'rootfs-' + args.profile + '-out')
artifacts = build / 'artifacts' / ('rootfs-' + args.profile)

# Preserve the provisioned password hash across incremental builds. SSH uses keys only.
root_hash = None
if resolved.exists():
    for line in resolved.read_text().splitlines():
        if line.startswith('BR2_TARGET_GENERIC_ROOT_PASSWD='):
            root_hash = line.split('=', 1)[1].strip('"')
if root_hash is None:
    root_hash = crypt.crypt(secrets.token_urlsafe(48), crypt.mksalt(crypt.METHOD_SHA512))

key_dir = overlay / 'root/.ssh'
key_dir.mkdir(parents=True, exist_ok=True)
key_dir.chmod(0o700)
keys = args.public_key.read_text().strip() + '\n'
additional_keys = support / 'additional-authorized-keys'
if additional_keys.exists():
    keys += additional_keys.read_text().strip() + '\n'
(key_dir / 'authorized_keys').write_text(keys)
(key_dir / 'authorized_keys').chmod(0o600)

files = {
    'etc/systemd/network/20-wired.network': '[Match]\nName=eth* en*\n\n[Network]\nDHCP=yes\n',
    'etc/systemd/system/dropbear.service.d/10-key-only.conf':
        '[Service]\nExecStart=\nExecStart=/usr/sbin/dropbear -F -R -s\n',
}
for name, content in files.items():
    path = overlay / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content)

config = (support / 'k7-base_defconfig').read_text()
if args.profile != 'base':
    config += '\n' + (support / 'k7-media.fragment').read_text()
if args.profile == 'display':
    config += '\n' + (support / 'k7-display.fragment').read_text()
values = {
    '@TOOLCHAIN@': project / 'build/imx415-sdk-build/prebuilts/gcc/linux-x86/aarch64/gcc-arm-10.3-2021.07-x86_64-aarch64-none-linux-gnu',
    '@ROOT_HASH@': root_hash,
    '@OVERLAY@': overlay,
    '@POST_BUILD@': support / 'rootfs-post-build.sh',
    '@ROOTFS_SIZE@': {'base': '256M', 'media': '512M', 'display': '768M'}[args.profile],
    '@MEDIA_OVERLAY@': support / 'media-overlay',
    '@PATCHES@': support / 'patches',
    '@DISPLAY_OVERLAY@': support / 'display-overlay',
}
for token, value in values.items():
    config = config.replace(token, str(value))
resolved.write_text(config)
(support / 'rootfs-post-build.sh').chmod(0o755)

command = ['make', '-C', str(source), 'O=' + str(output)]
if args.profile != 'base':
    command.append('BR2_EXTERNAL=' + str(support / 'buildroot-external'))
subprocess.run(command + ['BR2_DEFCONFIG=' + str(resolved), 'defconfig'], check=True)
subprocess.run(command + ['-j4'], check=True)
if args.profile != 'base':
    # Build against the completed target sysroot, never the old Ubuntu sysroot.
    app_output = build.parent / ('bsp-display-app' if args.profile == 'display' else 'bsp-app')
    subprocess.run([
        'cmake', '-S', str(project), '-B', str(app_output),
        '-DCMAKE_TOOLCHAIN_FILE=' + str(support / 'k7-buildroot-toolchain.cmake'),
        '-DRKROBOT_BSP_OUTPUT=' + str(output),
        '-DCMAKE_BUILD_TYPE=Release', '-DBUILD_TESTING=OFF',
        '-DRKROBOT_RECORDING=ON', '-DRKROBOT_K7_CAPTURE=ON',
        '-DRKROBOT_LOCAL_CONTROL=ON',
        '-DRKROBOT_QT_UI=' + ('ON' if args.profile == 'display' else 'OFF'),
        '-DRKROBOT_BSP_DISPLAY_SETUP=' + ('ON' if args.profile == 'display' else 'OFF'),
        '-DRKROBOT_QT5_MOC=' + str(output / 'host/bin/moc'),
        '-DRKROBOT_QT5_RCC=' + str(output / 'host/bin/rcc'),
        '-DRKROBOT_KERNEL_UAPI=' + str(build / 'kernel-uapi/include'),
    ], check=True)
    applications = ['rk3576', 'camera_probe', 'media_stream', 'isp_capture_probe',
                    'audio_denoise_pcm', 'isp_state_probe']
    if args.profile == 'display':
        applications.extend(['video_ui', 'display_setup'])
    subprocess.run(['cmake', '--build', str(app_output), '-j4', '--target']
                   + applications, check=True)
    target = output / 'target'
    bin_dir = target / 'opt/rk3576/bin'
    bin_dir.mkdir(parents=True, exist_ok=True)
    for name in applications:
        shutil.copy2(app_output / name, bin_dir / name)
    if args.profile == 'display':
        install_camera_ai(project, target)
    install_camera_iq(project, target)
    plugin = 'gstreamer-1.0/libgstrockchipmpp.so'
    shutil.copy2(app_output / plugin, target / 'usr/lib' / plugin)
    plugin_link = target / 'opt/rk3576/lib' / plugin
    plugin_link.parent.mkdir(parents=True, exist_ok=True)
    plugin_link.unlink(missing_ok=True)
    plugin_link.symlink_to('/usr/lib/' + plugin)
    # Regenerate both rootfs formats with the matching project binaries/plugin.
    subprocess.run(command + ['-j4'], check=True)
artifacts.mkdir(parents=True, exist_ok=True)
for name in ['rootfs.ext4', 'rootfs.tar.gz']:
    shutil.copy2(output / 'images' / name, artifacts / name)
shutil.copy2(output / '.config', artifacts / 'rootfs.config')
subprocess.run([str(output / 'host/sbin/e2fsck'), '-fn', str(artifacts / 'rootfs.ext4')], check=True)
print(args.profile + ' root filesystem built and checked:', artifacts)
