from pathlib import Path
import subprocess,tarfile,re,os,json,glob
root=Path.home()/'rkrobot-build-inputs'
root.mkdir(exist_ok=True)
package=root/'json-c-dev'
package.mkdir(exist_ok=True)
download=subprocess.run(['apt','download','libjson-c-dev=0.17-1build1'],cwd=package,text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
(root/'json-download.log').write_text(download.stdout)
if download.returncode: raise RuntimeError(download.stdout)
deb=next(package.glob('*.deb'))
subprocess.run(['dpkg-deb','-x',str(deb),str(package/'extracted')],check=True)
paths=set()
def add(path):
    path=Path(path)
    if not path.exists(): return
    # Preserve link names and include their targets, under usrmerge's canonical location.
    canonical=Path(str(path).replace('/lib/','/usr/lib/',1)) if str(path).startswith('/lib/') else path
    paths.add(canonical)
    if path.is_symlink(): paths.add(path.resolve())
for stem in ['libgstreamer-1.0.so','libgobject-2.0.so','libglib-2.0.so','libjson-c.so']:
    for path in Path('/usr/lib/aarch64-linux-gnu').glob(stem+'*'):
        add(path)
        text=subprocess.check_output(['ldd',str(path)],text=True,stderr=subprocess.STDOUT)
        for found in re.findall(r'(/(?:usr/)?lib/[^\s()]+)',text): add(found)
for pattern in ['crt*.o','Scrt*.o','libc.so*','libc_nonshared.a','libm.so*','libmvec.so*',
                'libpthread*','libdl*','librt*','libresolv.so*']:
    for path in Path('/usr/lib/aarch64-linux-gnu').glob(pattern): add(path)
archive=root/'k7-sysroot-inputs.tar.gz'
with tarfile.open(archive,'w:gz') as t:
    for path in [Path('/usr/include'),Path('/usr/lib/aarch64-linux-gnu/pkgconfig'),
                 Path('/usr/lib/aarch64-linux-gnu/glib-2.0/include')]:
        t.add(path,arcname=str(path).lstrip('/'))
    for path in sorted(paths): t.add(path,arcname=str(path).lstrip('/'),recursive=False)
    for path in (package/'extracted').rglob('*'):
        if path.is_file() or path.is_symlink():
            t.add(path,arcname=str(path.relative_to(package/'extracted')),recursive=False)
(root/'manifest.json').write_text(json.dumps({'os_release':Path('/etc/os-release').read_text(),
 'json_dev':deb.name,'archive_bytes':archive.stat().st_size,'libraries':[str(p) for p in sorted(paths)]},indent=2))
print(archive,archive.stat().st_size)
