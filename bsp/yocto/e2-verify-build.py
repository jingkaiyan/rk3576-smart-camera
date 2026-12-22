"""Verify payload identity, explicitly excluding ext4 filesystem metadata."""
from pathlib import Path
import hashlib, sys
p = Path(sys.argv[1])
def check(ok, msg):
    if not ok:
        raise SystemExit(msg)
for suffix in ('manifest','links','sha256'):
    first=(p/('first.'+suffix)).read_bytes()
    check(first and first==(p/'release'/('second.'+suffix)).read_bytes(),suffix+' mismatch')
    print(suffix,len(first.splitlines()))
manifest={line.split()[1]:line.split()[0] for line in (p/'first.sha256').read_text().splitlines()}
built={line.split()[1]:line.split()[0] for line in (p/'forced.txt').read_text().splitlines()}
check(set(built)==set('dma_session video_ui stream_service monitor_service display_setup camera_substreams srt_control srt_link srt_direct srt_udp_proxy k7_signal resource_status dma_capture_service rkcam-memstat rkcam-trace'.split()),'target list mismatch')
for exe,sha in built.items():
    check(manifest['opt/rk3576/bin/'+exe]==sha,exe+' changed')
for name in ('first.links','first.sha256'):
    check('k7-compat' not in (p/name).read_text(),'old runtime detected')
for index in (Path(__file__).parent/'meta-k7/recipes-multimedia/k7-runtime/files/k7-media.sha256',p/'release.sha256'):
    for line in index.read_text().splitlines():
        h,name=line.split()
        digest=hashlib.sha256()
        with (p/name).open('rb') as f:
            for chunk in iter(lambda:f.read(1048576),b''):
                digest.update(chunk)
        check(digest.hexdigest()==h,name+' invalid')
print('verified',len(built),'binaries and all archive digests')
