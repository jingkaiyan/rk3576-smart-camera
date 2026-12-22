"""Seal the reviewed K7 BSP snapshot as a deterministic Yocto input."""
from pathlib import Path
import subprocess as sp, shutil, tempfile, sys, os, hashlib
src, tool, out = (Path(a).resolve() for a in sys.argv[1:])
def elf(*args):
    return sp.check_output([tool,*args],text=True).strip()
with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
    root=Path(tmp)/'payload'
    shutil.copytree(src,root,symlinks=True)
    vendor=root/'opt/k7-media'
    (root/'opt/k7-compat').rename(vendor)
    lib=vendor/'lib'
    for p in lib.iterdir():
        if p.is_dir() and not p.is_symlink() and p.name not in ('gstreamer-1.0','qt','gio','libv4l','ossl-modules','engines-3'):
            shutil.rmtree(p)
    # glibc, the loader and compiler support must come from the target distro.
    for pattern in ('ld-*','*-2.33.so','libstdc++*','libgcc_s*','libatomic*','libgomp*','libnss_*','libc.so*','libpthread*','libdl.so*','libm.so*','librt.so*','libresolv*','libanl*','libutil.so*'):
        for p in lib.glob(pattern):
            p.unlink()
    for p in lib.iterdir():
        if p.is_symlink() and not p.exists():
            p.unlink()
    for n in ['stream_service.feed','qt_event_recording_probe-field','shared_encoder_backpressure_test','dma_camera_lifecycle_test']:
        (root/'opt/rk3576/bin'/n).unlink(missing_ok=True)
    units=root/'etc/systemd/system'
    (units/'rk3576-camera-monitor.service.d/90-optional-display.conf').unlink(missing_ok=True)
    for n in ['k7-camera-start.sh','k7-panel.sh']:
        shutil.copyfile(Path('config')/n,root/'opt/rk3576/bin'/n)
    for p in sorted(root.rglob('*')):
        if p.is_symlink() or not p.is_file():continue
        if p.suffix in ('.pem','.key','.p12','.pfx') or p.name=='authorized_keys':
            raise ValueError(p)
        data=p.read_bytes()
        if data.startswith(b'\x7fELF'):
            if p.parent in (root/'opt/rk3576/bin',root/'usr/bin'):
                elf('--set-interpreter','/lib/ld-linux-aarch64.so.1','--force-rpath','--set-rpath','/opt/k7-media/lib:/opt/rk3576/lib',p)
                assert elf('--print-interpreter',p)=='/lib/ld-linux-aarch64.so.1'
                print(p.name,elf('--print-needed',p).replace('\n',' '))
        elif b'/opt/k7-compat' in data:
            p.write_bytes(data.replace(b'/opt/k7-compat/lib/ld-linux-aarch64.so.1 --library-path /opt/k7-compat/lib ',b'').replace(b'/opt/k7-compat',b'/opt/k7-media'))
    for unit in ['rk3576-srt-control','rk3576-srt-link','rk3576-srt-direct','rk3576-signal','k7-tail',*(f'k7-srt-udp@{p}' for p in (34610,34611,34612)),'rk3576-camera-substreams']:
        dest='rk3576-camera-monitor' if unit.endswith('substreams') else 'multi-user'
        folder=units/(dest+('.service' if dest!='multi-user' else '.target')+'.wants')
        folder.mkdir(exist_ok=True)
        target=unit if '@' not in unit else unit.split('@')[0]+'@'
        assert (units/(target+'.service')).exists()
        (folder/(unit+'.service')).symlink_to('../'+target+'.service')
    sp.run(['tar','--sort=name','--owner=0','--group=0','--mtime=@1700000000','-C',root,'-czf',out,'etc','opt','usr'],check=True)
    print(hashlib.sha256(out.read_bytes()).hexdigest())
