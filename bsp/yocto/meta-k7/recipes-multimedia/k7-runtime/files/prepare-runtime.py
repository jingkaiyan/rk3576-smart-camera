#!/usr/bin/env python3
"""Create the first-stage K7 media compatibility package from captured inputs."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tarfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--workspace', type=Path, required=True)
args = parser.parse_args()
workspace = args.workspace.resolve()
baseline = workspace / 'inputs/baseline'
stage = workspace / 'inputs/runtime-stage'
assert (baseline / 'opt/rk3576/bin/video_ui').is_file()
assert not stage.is_symlink()
assert stage.resolve().parent == (workspace / 'inputs').resolve()
if stage.exists():
    shutil.rmtree(stage)
compat = stage / 'opt/k7-compat'
compat.mkdir(parents=True)
shutil.copytree(baseline / 'usr/lib', compat / 'lib', symlinks=True)
shutil.copytree(baseline / 'opt/rk3576', stage / 'opt/rk3576', symlinks=True)

for p in (stage / 'opt/rk3576/bin').glob('*.before-*'):
    p.unlink()
for p in (stage / 'opt/rk3576/config').glob('*.before-*'):
    p.unlink()

binaries = list((stage / 'opt/rk3576/bin').iterdir())
for source, name in [('usr/bin/rkaiq_3A_server', 'rkaiq_3A_server'),
                     ('usr/libexec/gstreamer-1.0/gst-plugin-scanner', 'k7-gst-plugin-scanner')]:
    target = stage / 'usr/bin' / name
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(baseline / source, target)
    binaries.append(target)
for binary in binaries:
    if binary.is_file() and not binary.is_symlink():
        with binary.open('rb') as f:
            magic = f.read(4)
        if magic == b'\x7fELF':
            subprocess.run(['patchelf', '--set-interpreter', '/opt/k7-compat/lib/ld-linux-aarch64.so.1',
                            '--force-rpath', '--set-rpath', '/opt/k7-compat/lib:/opt/rk3576/lib',
                            str(binary)], check=True)

for name in ['etc/fonts', 'usr/share/fonts', 'usr/share/fontconfig']:
    target = compat / name
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(baseline / name, target, symlinks=True)
for p in (compat / 'etc/fonts').rglob('*'):
    if p.is_file() and not p.is_symlink():
        text = p.read_text().replace('/usr/share/fonts', '/opt/k7-compat/usr/share/fonts')
        p.write_text(text.replace('/usr/share/fontconfig', '/opt/k7-compat/usr/share/fontconfig'))
shutil.copytree(baseline / 'etc/iqfiles', stage / 'etc/iqfiles', symlinks=True)
shutil.copytree(baseline / 'lib/modules', stage / 'usr/lib/modules', symlinks=True)
with tarfile.open(workspace / 'inputs/k7-qml-audio.tar.gz') as archive:
    members = [m for m in archive.getmembers() if m.name == 'usr/qml' or m.name.startswith('usr/qml/')]
    for member in members:
        assert not Path(member.name).is_absolute() and '..' not in Path(member.name).parts
    archive.extractall(stage, members=members)
shutil.move(str(stage / "usr/qml"), str(compat / "qml"))

units = stage / 'usr/lib/systemd/system'
units.mkdir(parents=True)
for name in ['rk3576-display.service', 'rkaiq_3A.service', 'k7-iq-select.service', 'k7-camera-mode@.service']:
    source = baseline / 'etc/systemd/system' / name
    shutil.copy2(source, units / name)
    dropins = source.with_name(name + '.d')
    if dropins.exists():
        shutil.copytree(dropins, units / (name + '.d'))
shutil.copytree(baseline / 'etc/systemd/system/alsa-restore.service.d', units / 'alsa-restore.service.d')
(units / 'rk3576-display.service.d/99-yocto-compat.conf').write_text('''[Service]
Environment=QT_PLUGIN_PATH=/opt/k7-compat/lib/qt/plugins
Environment=QML2_IMPORT_PATH=/opt/k7-compat/qml
Environment=GST_PLUGIN_SYSTEM_PATH_1_0=/opt/k7-compat/lib/gstreamer-1.0
Environment=GST_PLUGIN_PATH=/opt/rk3576/lib/gstreamer-1.0
Environment=GST_PLUGIN_SCANNER=/usr/bin/k7-gst-plugin-scanner
Environment=FONTCONFIG_PATH=/opt/k7-compat/etc/fonts
Environment=FONTCONFIG_FILE=/opt/k7-compat/etc/fonts/fonts.conf
''')
shutil.copy2(workspace / 'inputs/k7-camera-boot-mode-yocto', stage / 'opt/rk3576/bin/k7-camera-boot-mode')
# Qualified FITs are shared on /data, outside both updatable root slots.
shutil.rmtree(stage / 'opt/rk3576/hdr2-boot-staging-v1', ignore_errors=True)
# Empty vendor RUNPATH tags block the executable's inherited private RPATH.
# Remove library-local overrides; keep the private RPATH on each executable.
for directory in [compat / 'lib', compat / 'qml', stage / 'opt/rk3576/lib']:
    for library in directory.rglob('*'):
        if library.is_file() and not library.is_symlink():
            with library.open('rb') as f:
                magic = f.read(4)
            if magic == b'\x7fELF':
                tags = subprocess.check_output(['readelf', '-d', str(library)], stderr=subprocess.DEVNULL)
                if b'(RUNPATH)' in tags or b'(RPATH)' in tags:
                    subprocess.run(['patchelf', '--remove-rpath', str(library)], check=True)
for directory in [stage / 'opt/rk3576', compat]:
    for link in directory.rglob('*'):
        if link.is_symlink():
            old = os.readlink(link)
            if old.startswith('/usr/lib/'):
                new = '/opt/k7-compat/lib/' + old[len('/usr/lib/'):]
                link.unlink(); link.symlink_to(new)
            elif old.startswith('/usr/qml/'):
                new = '/opt/k7-compat/qml/' + old[len('/usr/qml/'):]
                link.unlink(); link.symlink_to(new)
output = Path(__file__).with_name('k7-runtime.tar.gz')
with tarfile.open(output, 'w:gz', compresslevel=1) as archive:
    for item in sorted(stage.iterdir()):
        archive.add(item, arcname=item.name)
print('Media runtime packaged:', output.stat().st_size, 'bytes')
