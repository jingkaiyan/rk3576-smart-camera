"""Check documentation, build inputs and Yocto export without touching the board."""
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile
from urllib.parse import unquote

root = Path(__file__).resolve().parents[1]
layer = root / 'bsp/meta-rk3576-product'
pages = set((root/'docs').rglob('*.md'))
pages.update(root/p for p in ['README.md', 'tests/README.md', 'android/README.md',
    'tools/README.md', 'bsp/README.md', 'server/README.md', 'server/stream-gateway/README.md',
    'ota/README.md'])
pages.update((root/'bsp').glob('*/README.md'))
count = 0
for page in sorted(pages):
    for link in re.findall(r'\]\(([^)]+)\)', page.read_text()):
        if ':' in link:
            continue
        target = page.parent / unquote(link.split('#')[0])
        if not target.exists():
            raise SystemExit(f'{page.relative_to(root)} -> {link}')
        count += 1
print(f'{count} local links checked')

# Prose can refer to tests inside backticks as well as through Markdown links.
for page in sorted(pages):
    for old in re.findall(r'(?<![a-zA-Z0-9_/-])tests/[\w.-]+\.(?:cpp|hpp|py|sh)(?![a-zA-Z0-9_/])', page.read_text()):
        if not (root/old).is_file() and list((root/'tests').glob('*/'+Path(old).name)):
            raise SystemExit(f'{page.relative_to(root)} still uses the previous path {old}')
for source in ('src', 'tests', 'bsp', 'ota', 'tools', 'server', 'android', 'models', 'docs'):
    for path in (root/source).rglob('*'):
        if path.is_symlink() and not path.exists():
            raise SystemExit(f'Broken symlink: {path.relative_to(root)}')

cmake = (root/'CMakeLists.txt').read_text()
for path in re.findall(r'\b(?:tests|src|tools|bsp)/[\w./-]+\.(?:cpp|hpp|py|qml|qrc|in)\b', cmake):
    if not (root/path).is_file():
        raise SystemExit(f'Missing CMake input: {path}')
with tempfile.TemporaryDirectory() as tmp:
    archive = Path(tmp)/'camera.tar.gz'
    subprocess.run(['python3', '-B', layer/'export.py', archive], cwd=root, check=True)
    with tarfile.open(archive) as bundle:
        names = bundle.getnames()
        if len(set(names)) != len(names):
            raise SystemExit('Duplicate paths in Yocto application archive')
        for item in bundle:
            if not item.isfile() or item.name.endswith('.key') or 'private' in Path(item.name).parts:
                raise SystemExit(f'Unexpected archive entry: {item.name}')
        print(f'{len(names)} application files exported')
