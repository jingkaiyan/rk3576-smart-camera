#!/usr/bin/env python3
"""Build and package the K7 perf analysis tools using the BSP toolchain."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tarfile

PREFIX = Path('/opt/rk3576/tools/perf')
BASE_LIBRARIES = {'libc.so.6', 'libm.so.6', 'libpthread.so.0', 'librt.so.1',
                  'libdl.so.2', 'ld-linux-aarch64.so.1', 'libgcc_s.so.1'}
DEPENDENCIES = ['elfutils', 'libunwind', 'libbpf', 'slang', 'xz', 'zstd',
                'binutils', 'numactl']


def run(command, **kwargs):
    subprocess.run([str(value) for value in command], check=True, **kwargs)


def root_owned(info):
    info.uid = info.gid = 0
    info.uname = info.gname = 'root'
    return info


def package(output, bsp, source, cross):
    root = output / 'package'
    tools = root / PREFIX.relative_to('/')
    binaries = tools / 'bin'
    libraries = tools / 'lib'
    binaries.mkdir(parents=True, exist_ok=True)
    libraries.mkdir(parents=True, exist_ok=True)
    # Keep perf's own symbols for its unwinder self-test.
    shutil.copy2(output / 'perf', binaries / 'perf')
    binutils = bsp / 'rootfs-media-out/build/binutils-2.40/binutils'
    for name in ('objdump', 'addr2line'):
        run([f'{cross}strip', '-o', binaries / name, binutils / name])

    # Bundle SONAME files privately; leave the running system's libc untouched.
    sysroot = bsp / 'rootfs-media-out/host/aarch64-buildroot-linux-gnu/sysroot'
    pending = list(binaries.iterdir())
    copied = set()
    while pending:
        file = pending.pop()
        dynamic = subprocess.check_output([f'{cross}readelf', '-d', str(file)], text=True)
        for name in re.findall(r'Shared library: \[(.*?)\]', dynamic):
            if name in BASE_LIBRARIES or name in copied:
                continue
            candidates = [sysroot / directory / name for directory in ('usr/lib', 'lib')]
            candidates.extend(binutils.parent.glob(f'*/.libs/{name}'))
            original = next((path for path in candidates if path.exists()), None)
            if original is None:
                raise FileNotFoundError(f'Missing runtime library {name} required by {file.name}')
            destination = libraries / name
            shutil.copy2(original.resolve(), destination)
            run([f'{cross}strip', '--strip-unneeded', destination])
            copied.add(name)
            pending.append(destination)

    share = tools / 'share/doc/perf-tip'
    share.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source / 'Documentation/tips.txt', share / 'tips.txt')
    scripts = tools / 'libexec/perf-core/scripts'
    shutil.copytree(source / 'scripts', scripts, dirs_exist_ok=True)
    wrapper = root / 'opt/rk3576/bin/perf'
    wrapper.parent.mkdir(parents=True, exist_ok=True)
    wrapper.write_text('''#!/bin/sh
base=/opt/rk3576/tools/perf
export LD_LIBRARY_PATH="$base/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export PATH="$base/bin:$PATH"
export PERF_EXEC_PATH="$base/libexec/perf-core"
exec "$base/bin/perf" "$@"
''')
    wrapper.chmod(0o755)
    link = root / 'usr/bin/perf'
    link.parent.mkdir(parents=True, exist_ok=True)
    if not link.is_symlink():
        link.symlink_to('/opt/rk3576/bin/perf')
    with tarfile.open(output / 'perf-k7.tar', 'w') as archive:
        archive.add(root / 'opt', arcname='opt', filter=root_owned)
        archive.add(link, arcname='usr/bin/perf', filter=root_owned)
    print(output / 'perf-k7.tar')


def main():
    project = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel', type=Path, default=project / 'build/bsp-sdk/kernel-trace-src')
    parser.add_argument('--output', type=Path, default=project / 'build/k7-perf-full')
    parser.add_argument('--jobs', type=int, default=4)
    parser.add_argument('--skip-dependencies', action='store_true')
    args = parser.parse_args()
    bsp = project / 'build/bsp-sdk'
    # A local source archive can replace the generated trace tree between builds.
    restore = project / 'bsp/platform/restore-trace.sh'
    if args.kernel == bsp / 'kernel-trace-src' and not args.kernel.exists() and (project / 'build/storage-audit/trace.tar.zst').is_file():
        run(['bash', restore])
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if not args.skip_dependencies:
        run(['make', '-C', bsp / 'vendor/buildroot',
             f'O={bsp / "rootfs-media-out"}', *DEPENDENCIES])
    source = args.kernel.resolve() / 'tools/perf'
    cross = bsp / 'rootfs-media-out/host/bin/aarch64-none-linux-gnu-'
    # Avoid CR from SDK documentation appearing inside generated C literals.
    header = subprocess.check_output(['sh', 'util/generate-cmdlist.sh'], cwd=source)
    (output / 'common-cmds.h').write_bytes(header.replace(b'\r', b''))
    command = ['make', '-C', source, f'O={output}/', 'ARCH=arm64',
               f'CROSS_COMPILE={cross}', f'prefix={PREFIX}', 'LIBBPF_DYNAMIC=1',
               f'PKG_CONFIG={bsp / "rootfs-media-out/host/bin/pkg-config"}',
               'NO_AUXTRACE=1', 'NO_LIBPYTHON=1', 'NO_LIBPERL=1',
               'NO_GTK2=1', 'NO_JVMTI=1', f'-j{args.jobs}']
    run(command)
    features = (output / 'FEATURE-DUMP').read_text()
    for name in ('dwarf', 'libelf', 'libunwind', 'libdw-dwarf-unwind', 'bpf', 'libslang'):
        if f'feature-{name}=1\n' not in features:
            raise RuntimeError(f'Required perf feature missing: {name}')
    package(output, bsp, source, cross)


if __name__ == '__main__':
    main()
