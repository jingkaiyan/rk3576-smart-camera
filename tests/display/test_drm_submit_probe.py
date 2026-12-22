"""Fake-driver contract: arguments, return values, errno and diagnostic counts."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile

p = argparse.ArgumentParser()
p.add_argument('--probe', required=True)
p.add_argument('--driver', required=True)
p.add_argument('--asan-library')
a = p.parse_args()
with tempfile.TemporaryDirectory(prefix='drm-submit-contract-') as directory:
    prefix = str(Path(directory) / 'probe')
    preload = str(Path(a.probe).resolve())
    if a.asan_library:
        preload = str(Path(a.asan_library).resolve()) + ':' + preload
    env = dict(os.environ, LD_PRELOAD=preload, RKROBOT_DRM_TIMING_REPORT=prefix)
    env['LD_LIBRARY_PATH'] = str(Path(a.driver).resolve().parent) + ':' + env.get('LD_LIBRARY_PATH', '')
    subprocess.run([str(Path(a.driver).resolve())], env=env, check=True, timeout=10)
    files = list(Path(directory).glob('probe.*.json'))
    assert len(files) == 1
    report = json.loads(files[0].read_text())
    for name, failures in [('set_plane', 1), ('page_flip', 0), ('atomic_sync', 1), ('atomic_nonblock', 1)]:
        item = report['calls'][name]
        assert item['calls'] == 1 and item['failures'] == failures
        assert sum(item['histogram']) == 1 and item['total_us'] == item['max_us']
print('DRM probe: full argument forwarding, returns, errno and per-call accounting passed')
