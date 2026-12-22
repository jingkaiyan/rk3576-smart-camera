#!/usr/bin/env python3
"""Verified application-only updates for an already provisioned K7 project."""
import argparse
import contextlib
import fcntl
import gzip
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import platform
import re
import shutil
import signal
import stat
import subprocess
import sys
import tarfile
import uuid

MANAGED = ('build/qt-ui-k7/video_ui', 'build/qt-ui-k7/video_ui-drm',
           'build/qt-ui-k7/resource_probe')
RUNTIME = ('build/qt-runtime/', 'build/dds-runtime-k7/lib/',
           'build/qt-ui-k7/gstreamer-1.0/', 'build/qt-ui-k7/qt-plugin/')
BOOTSTRAP = ('tools/app_release.py', 'tools/run_qt_video.sh', 'tools/drm_display_session.py')
ESSENTIAL = ('build/qt-runtime/usr/lib/aarch64-linux-gnu/qt5/qml/QtQuick.2/libqtquick2plugin.so',)
SYSTEM_RUNTIME = tuple('/lib/aarch64-linux-gnu/' + name for name in (
    'libQt5Core.so.5', 'libQt5Gui.so.5', 'libQt5Quick.so.5', 'libQt5Qml.so.5',
    'libQt5Network.so.5', 'libQt5QmlModels.so.5', 'libgstreamer-1.0.so.0',
    'libgstvideo-1.0.so.0', 'libgstapp-1.0.so.0', 'libdrm.so.2', 'librga.so.2',
    'libmali.so.1', 'libstdc++.so.6', 'libc.so.6'))
MAX_FILE = 64 * 1024 * 1024
MODES = (0o700, 0o750, 0o755, 0o775)


def require(value, message):
    if not value:
        raise RuntimeError(message)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def file_hash(path):
    value = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(262144), b''):
            value.update(block)
    return value.hexdigest()


def sync_dir(path):
    descriptor = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def atomic(path, data, mode=0o600):
    temporary = path.with_name(path.name + '.tmp-' + uuid.uuid4().hex)
    try:
        with temporary.open('xb') as stream:
            os.fchmod(stream.fileno(), mode)
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
        sync_dir(path.parent)
    finally:
        temporary.unlink(missing_ok=True)


def encode(value):
    return (json.dumps(value, sort_keys=True, separators=(',', ':'), ensure_ascii=False) + '\n').encode()


def read_json(path, optional=False):
    if not path.exists() and not path.is_symlink() and optional:
        return None
    require(not path.is_symlink() and path.is_file() and path.stat().st_size <= 1048576,
            'Invalid release metadata: ' + str(path))
    return json.loads(path.read_bytes())


def private_dir(path):
    path.mkdir(mode=0o700, exist_ok=True)
    info = path.lstat()
    require(stat.S_ISDIR(info.st_mode) and info.st_uid == os.geteuid()
            and stat.S_IMODE(info.st_mode) == 0o700, 'Release directory must be owned and private')


def project_path(value):
    root = Path(value).resolve(strict=True)
    require(root.is_dir() and root.stat().st_uid == os.geteuid(), 'Run as the project owner')
    return root


@contextlib.contextmanager
def lease(root, exclusive=False, clean=True):
    state = root / '.app-release'
    private_dir(state)
    descriptor = os.open(state / 'lock', os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
    try:
        info = os.fstat(descriptor)
        require(stat.S_ISREG(info.st_mode) and info.st_uid == os.geteuid()
                and stat.S_IMODE(info.st_mode) == 0o600, 'Invalid release lock')
        fcntl.flock(descriptor, (fcntl.LOCK_EX if exclusive else fcntl.LOCK_SH) | fcntl.LOCK_NB)
        if clean:
            require(not (state / 'pending.json').exists() and not (state / 'pending.json').is_symlink(),
                    'Incomplete application transaction: run recover')
        yield state
    finally:
        os.close(descriptor)


def target(root, name):
    require(name in MANAGED, 'Unknown managed file')
    path = root
    for part in PurePosixPath(name).parts:
        path = path / part
        require(not path.is_symlink(), 'Managed paths cannot contain symlinks')
    require(path.parent.is_dir() and path.parent.stat().st_uid == os.geteuid(), 'Invalid target parent')
    return path


def identity():
    compatible = Path('/proc/device-tree/compatible')
    return dict(system=platform.system(), machine=platform.machine(), kernel=platform.release(),
                compatible=compatible.read_bytes().decode().strip('\0').split('\0') if compatible.exists() else [])


def baseline(root):
    require(identity()['machine'] == 'aarch64' and 'rockchip,rk3576' in identity()['compatible'],
            'Baseline must be captured on the RK3576 board')
    files = {}
    cache = {}
    for prefix in RUNTIME:
        directory = root / prefix
        require(directory.is_dir(), 'Missing private runtime: ' + prefix)
        for path in sorted(directory.rglob('*')):
            if path.is_file():
                actual = path.resolve(strict=True)
                require(actual.is_relative_to(root), 'Runtime symlink escapes project')
                if actual not in cache:
                    cache[actual] = file_hash(actual)
                files[path.relative_to(root).as_posix()] = cache[actual]
    for name in (*ESSENTIAL, *BOOTSTRAP, 'config/qt-kms.json'):
        require((root / name).is_file(), 'Missing prerequisite: ' + name)
        files[name] = file_hash(root / name)
    return dict(schema=1, identity=identity(), files=files,
                system_files={name: file_hash(Path(name)) for name in SYSTEM_RUNTIME})


def validate_baseline(value):
    require(value.get('schema') == 1 and isinstance(value.get('files'), dict), 'Unsupported baseline')
    require(value['identity']['machine'] == 'aarch64' and 'rockchip,rk3576' in value['identity']['compatible'],
            'Incorrect target baseline')
    require(set(ESSENTIAL + BOOTSTRAP).issubset(value['files']), 'Incomplete runtime baseline')
    require(isinstance(value.get('system_files'), dict)
            and set(value['system_files']) == set(SYSTEM_RUNTIME), 'Incomplete system runtime baseline')
    for sha in value['system_files'].values():
        require(isinstance(sha, str) and re.fullmatch('[0-9a-f]{64}', sha), 'Invalid system digest')
    require(0 < len(value['files']) <= 4096, 'Invalid runtime file count')
    for name, sha in value['files'].items():
        path = PurePosixPath(name)
        require(not path.is_absolute() and '..' not in path.parts and '\\' not in name,
                'Unsafe prerequisite path')
        require(name.startswith(RUNTIME) or name in (*BOOTSTRAP, 'config/qt-kms.json'),
                'Unknown prerequisite namespace')
        require(re.fullmatch('[0-9a-f]{64}', sha), 'Invalid prerequisite digest')


def preflight(root, value):
    validate_baseline(value)
    require(identity() == value['identity'], 'Board/kernel baseline mismatch')
    for name, expected in value['system_files'].items():
        require(Path(name).is_file() and file_hash(Path(name)) == expected,
                'System runtime prerequisite changed: ' + name)
    for name, expected in value['files'].items():
        path = root / name
        require(path.is_file() and path.resolve().is_relative_to(root) and file_hash(path) == expected,
                'Runtime prerequisite changed: ' + name)


def arm_elf(data):
    return len(data) >= 20 and data[:6] == b'\x7fELF\x02\x01' and int.from_bytes(data[18:20], 'little') == 183


def make(root, output, version, prerequisites):
    require(re.fullmatch('[A-Za-z0-9][A-Za-z0-9_.-]{0,63}', version), 'Invalid version')
    validate_baseline(prerequisites)
    payload = {}
    for name in MANAGED:
        source = root / name
        if name.endswith('video_ui-drm'):
            source = root / 'build/qt-ui-k7/video_ui'
        data = source.read_bytes()
        require(len(data) <= MAX_FILE and arm_elf(data), 'Payload is not an ARM64 ELF: ' + name)
        payload[name] = data
    manifest = dict(schema=1, version=version, baseline=prerequisites,
                    files={name: dict(sha256=digest(data), size=len(data), mode=0o755)
                           for name, data in payload.items()})
    require(not output.exists(), 'Output already exists')
    with output.open('xb') as raw, gzip.GzipFile(fileobj=raw, filename='', mode='wb', mtime=0) as zipped:
        with tarfile.open(fileobj=zipped, mode='w', format=tarfile.USTAR_FORMAT) as archive:
            for name, data in [('manifest.json', encode(manifest)), *sorted(payload.items())]:
                info = tarfile.TarInfo(name)
                info.size = len(data)
                info.mode = 0o644 if name == 'manifest.json' else 0o755
                info.mtime = info.uid = info.gid = 0
                archive.addfile(info, io.BytesIO(data))
    return dict(version=version, sha256=file_hash(output), bytes=output.stat().st_size)


def unpack(package):
    data = {}
    with gzip.open(package, 'rb') as stream:
        raw = stream.read(MAX_FILE * 3 + 2 * 1048576 + 1)
    require(len(raw) <= MAX_FILE * 3 + 2 * 1048576, 'Decompressed archive exceeds budget')
    with tarfile.open(fileobj=io.BytesIO(raw), mode='r:') as archive:
        for member in archive:
            require(member.isfile() and member.name in (*MANAGED, 'manifest.json')
                    and member.name not in data, 'Unsafe, duplicate or unknown archive member')
            require(0 <= member.size <= (1048576 if member.name == 'manifest.json' else MAX_FILE),
                    'Archive member exceeds its budget')
            data[member.name] = archive.extractfile(member).read()
    require(set(data) == set(MANAGED) | {'manifest.json'}, 'Incomplete application package')
    manifest = json.loads(data.pop('manifest.json'))
    require(manifest.get('schema') == 1 and set(manifest['files']) == set(MANAGED), 'Invalid manifest')
    require(re.fullmatch('[A-Za-z0-9][A-Za-z0-9_.-]{0,63}', manifest['version']), 'Invalid package version')
    validate_baseline(manifest['baseline'])
    for name, content in data.items():
        item = manifest['files'][name]
        require(item == dict(sha256=digest(content), size=len(content), mode=0o755)
                and arm_elf(content), 'Invalid payload: ' + name)
    return manifest, data


@contextlib.contextmanager
def idle(root):
    descriptors = []
    try:
        paths = [root / 'build/qt-ui-k7/preview-ui.lock']
        display = Path('/run/lock/rk3576-display.lock')
        if display.exists():
            paths.insert(0, display)
        for path in paths:
            flags = os.O_RDONLY if path == display else os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW
            descriptor = os.open(path, flags | os.O_CLOEXEC, 0o600)
            descriptors.append(descriptor)
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        for entry in Path('/proc').iterdir():
            if not entry.name.isdigit():
                continue
            try:
                executable = os.readlink(entry / 'exe').removesuffix(' (deleted)')
                require(executable not in [str(root / name) for name in MANAGED[:2]], 'A UI is active')
            except (FileNotFoundError, ProcessLookupError, PermissionError):
                pass
        yield
    finally:
        for descriptor in reversed(descriptors):
            os.close(descriptor)


def metadata(state, name, value):
    path = state / name
    if value is None:
        path.unlink(missing_ok=True)
        sync_dir(state)
    else:
        atomic(path, encode(value))


def validate_transaction(record):
    require(record.get('schema') == 1 and re.fullmatch('[0-9a-f]{32}', record['id']), 'Invalid transaction')
    require([item['path'] for item in record['files']] == list(MANAGED), 'Invalid transaction targets')
    for item in record['files']:
        require(re.fullmatch('[0-9a-f]{64}', item['old_sha']) and re.fullmatch('[0-9a-f]{64}', item['new_sha'])
                and item['old_mode'] in MODES and item['new_mode'] in MODES, 'Invalid transaction file metadata')


def last_transaction(state):
    pointer = read_json(state / 'last.json', True)
    if pointer is None:
        return None
    require(set(pointer) == {'id'} and re.fullmatch('[0-9a-f]{32}', pointer['id']),
            'Invalid transaction history pointer')
    directory = state / 'transactions' / pointer['id']
    for path in (state / 'transactions', directory):
        info = path.lstat()
        require(stat.S_ISDIR(info.st_mode) and info.st_uid == os.geteuid()
                and stat.S_IMODE(info.st_mode) == 0o700, 'Invalid transaction directory')
    record = read_json(directory / 'record.json')
    validate_transaction(record)
    require(record['id'] == pointer['id'], 'Transaction identity mismatch')
    return record


def restore(root, state, record):
    validate_transaction(record)
    backups = state / 'transactions' / record['id']
    for directory in (state / 'transactions', backups):
        info = directory.lstat()
        require(stat.S_ISDIR(info.st_mode) and info.st_uid == os.geteuid()
                and stat.S_IMODE(info.st_mode) == 0o700, 'Invalid backup directory')
    # Validate every before-image and target before restoring any of them.
    images = []
    for index, item in enumerate(record['files']):
        path = target(root, item['path'])
        backup = backups / f'{index}.before'
        require(not backup.is_symlink() and backup.is_file() and file_hash(backup) == item['old_sha'],
                'Backup validation failed')
        require(path.is_file() and file_hash(path) in (item['old_sha'], item['new_sha']),
                'Managed file changed externally; recovery refused')
        images.append((path, backup.read_bytes(), item['old_mode']))
    for path, content, mode in images:
        atomic(path, content, mode)
    metadata(state, 'active.json', record['old_active'])
    metadata(state, 'last.json', record['old_last'])
    (state / 'pending.json').unlink()
    sync_dir(state)


def apply(root, state, data, active, action, checkpoint=None, modes=None):
    require(set(data) == set(MANAGED), 'Incomplete transaction')
    size = sum(len(content) for content in data.values())
    require(shutil.disk_usage(root).free >= size * 2 + 256 * 1048576, 'Insufficient disk reserve')
    transactions = state / 'transactions'
    private_dir(transactions)
    identifier = uuid.uuid4().hex
    backups = transactions / identifier
    private_dir(backups)
    old_active = read_json(state / 'active.json', True)
    old_last = read_json(state / 'last.json', True)
    files = []
    for index, name in enumerate(MANAGED):
        path = target(root, name)
        info = path.stat()
        require(stat.S_ISREG(info.st_mode) and info.st_uid == os.geteuid()
                and stat.S_IMODE(info.st_mode) in MODES, 'Invalid managed file ownership/mode')
        before = path.read_bytes()
        atomic(backups / f'{index}.before', before)
        files.append(dict(path=name, old_sha=digest(before), old_mode=stat.S_IMODE(info.st_mode),
                          new_sha=digest(data[name]), new_mode=modes[name] if modes else 0o755))
    sync_dir(transactions)
    record = dict(schema=1, id=identifier, action=action, files=files,
                  old_active=old_active, old_last=old_last, new_active=active)
    atomic(backups / 'record.json', encode(record))
    atomic(state / 'pending.json', encode(record))
    try:
        for index, item in enumerate(files):
            atomic(target(root, item['path']), data[item['path']], item['new_mode'])
            if checkpoint:
                checkpoint(index + 1)
        for item in files:
            require(file_hash(target(root, item['path'])) == item['new_sha'], 'Write verification failed')
        metadata(state, 'active.json', active)
        metadata(state, 'last.json', dict(id=identifier))
        (state / 'pending.json').unlink()
        sync_dir(state)
    except Exception:
        restore(root, state, record)
        raise
    return dict(transaction=identifier, active=active)


def install(root, package, expected, checkpoint=None):
    require(re.fullmatch('[0-9a-f]{64}', expected) and file_hash(package) == expected, 'Package digest mismatch')
    manifest, data = unpack(package)
    with lease(root, True) as state, idle(root):
        preflight(root, manifest['baseline'])
        current = read_json(state / 'active.json', True)
        active = dict(version=manifest['version'], package_sha256=expected)
        if current and current['version'] == active['version']:
            require(current == active and all(file_hash(target(root, name)) == digest(content)
                    and stat.S_IMODE(target(root, name).stat().st_mode) == 0o755
                    for name, content in data.items()), 'Version identity conflict')
            return dict(unchanged=True, active=active)
        return apply(root, state, data, active, 'install', checkpoint)


def recover(root):
    with lease(root, True, False) as state, idle(root):
        record = read_json(state / 'pending.json', True)
        if record is None:
            return dict(unchanged=True)
        restore(root, state, record)
        return dict(recovered=record['id'])


def rollback(root):
    with lease(root, True) as state, idle(root):
        record = last_transaction(state)
        require(record is not None, 'No transaction to roll back')
        validate_transaction(record)
        data = {}
        modes = {}
        for index, item in enumerate(record['files']):
            require(file_hash(target(root, item['path'])) == item['new_sha'], 'Current release changed externally')
            path = state / 'transactions' / record['id'] / f'{index}.before'
            require(not path.is_symlink() and file_hash(path) == item['old_sha'], 'Invalid rollback image')
            data[item['path']] = path.read_bytes()
            modes[item['path']] = item['old_mode']
        return apply(root, state, data, record['old_active'], 'rollback', modes=modes)


def launch(root, arguments):
    require(arguments and arguments[0] in [str(root / name) for name in MANAGED[:2]], 'Unknown application')
    with lease(root):
        child = None
        received = None
        def forward(number, _):
            nonlocal received
            received = signal.SIGTERM if number == signal.SIGHUP else number
            if child and child.poll() is None:
                child.send_signal(received)
        for number in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
            signal.signal(number, forward)
        child = subprocess.Popen(arguments)
        if received:
            child.send_signal(received)
        return child.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('baseline', 'make', 'verify', 'install', 'rollback', 'recover', 'guard', 'status', 'launch'))
    parser.add_argument('--project', type=Path, required=True)
    parser.add_argument('--package', type=Path)
    parser.add_argument('--sha256')
    parser.add_argument('--version')
    parser.add_argument('--baseline', type=Path)
    raw = sys.argv[1:]
    separator = raw.index('--') if '--' in raw else len(raw)
    args = parser.parse_args(raw[:separator])
    arguments = raw[separator + 1:]
    require(not arguments or args.action == 'launch', 'Unexpected application arguments')
    root = project_path(args.project)
    if args.action == 'baseline':
        result = baseline(root)
    elif args.action == 'make':
        require(args.package and args.version and args.baseline, 'make requires package, version, baseline')
        result = make(root, args.package, args.version, read_json(args.baseline))
    elif args.action == 'verify':
        manifest, _ = unpack(args.package)
        result = dict(version=manifest['version'], sha256=file_hash(args.package), verified=True)
    elif args.action == 'install':
        require(args.package and args.sha256, 'install requires package and external sha256')
        result = install(root, args.package, args.sha256)
    elif args.action == 'rollback':
        result = rollback(root)
    elif args.action == 'recover':
        result = recover(root)
    elif args.action == 'launch':
        return launch(root, arguments)
    elif args.action == 'guard':
        with lease(root):
            result = dict(clean=True)
    else:
        with lease(root, clean=False) as state:
            previous = last_transaction(state)
            matches = previous is None or all(
                target(root, item['path']).is_file()
                and file_hash(target(root, item['path'])) == item['new_sha']
                and stat.S_IMODE(target(root, item['path']).stat().st_mode) == item['new_mode']
                for item in previous['files'])
            result = dict(active=read_json(state / 'active.json', True),
                          pending=read_json(state / 'pending.json', True) is not None, files_match=matches)
    print(json.dumps(result, ensure_ascii=False))
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ValueError, KeyError, TypeError, AttributeError, tarfile.TarError) as error:
        print('Application release refused: ' + str(error), file=sys.stderr)
        sys.exit(1)
