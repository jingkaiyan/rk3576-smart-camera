"""Run in the repository root. No CMake build directory is consulted."""
import re, subprocess, sys
from pathlib import Path
from xml.etree import ElementTree
p=Path(__file__).resolve().parent
make=(p/'recipes-apps/camera/files/Makefile').read_text()
files={Path(s) for s in re.findall(r'^[^: ]+\.o: (\S+)$',make,re.M)
       if not s.startswith(('moc_', 'qrc_'))}
# Preserve the flat source layout used by the Yocto recipe.
local = {}
for src in Path("src").glob("*/*"):
    if src.suffix not in {".cpp", ".hpp", ".qrc", ".qml", ".frag", ".inc", ".h"}:
        continue
    name = Path(src.name)
    if name in local or name.exists() or src.parent.is_symlink():
        raise ValueError(f"Ambiguous source: {src}")
    local[name] = src
    if src.suffix in {".hpp", ".h", ".inc", ".qrc"}:
        files.add(name)
for pattern in ('*.h','*.inc','third_party/libfvad/**/*.h','third_party/qt-qpa-5.15.13/*.h',
                'third_party/sdk/rknn-2.3.0/include/*.h','bsp/yocto/fhd60/release/live.inc'):
    files.update(Path('.').glob(pattern))
files.update(Path(x.text) for x in ElementTree.parse('src/display/qt_video.qrc').iter('file'))
# Keep the validated Yocto archive paths independent of repository layout.
local[Path("support/bsp/display_setup.cpp")] = Path("bsp/platform/display_setup.cpp")
prefixes = {"third_party/sdk/": "support/sdk/", "bsp/yocto/": "support/yocto/"}
for f in list(files):
    for path, archive in prefixes.items():
        if str(f).startswith(path):
            name = Path(archive + str(f)[len(path):])
            files.remove(f)
            files.add(name)
            local[name] = f
sources = [local.get(f, f) for f in sorted(files)]
for f in sources:
    if not f.is_file() or f.is_symlink() or f.is_absolute() or '..' in f.parts or f.parts[0]=='build':
        raise ValueError(f)
subprocess.run(['tar','--sort=name','--owner=0','--group=0','--mtime=@1700000000','-czf',sys.argv[1],'--transform=s,^src/[^/]*/,,','--transform=s,^third_party/sdk/,support/sdk/,','--transform=s,^bsp/yocto/,support/yocto/,','--transform=s,^bsp/platform/,support/bsp/,','--',*sources],check=True)
