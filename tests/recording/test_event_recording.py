"""Real H265/MP4 event evidence and crash-commit recovery. No camera or MIC."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import time
import uuid

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True)
parser.add_argument('--index-binary')
parser.add_argument('--output', default='build/event-evidence-' + uuid.uuid4().hex[:12])
args = parser.parse_args()
binary = str(Path(args.binary).resolve())
root = Path(args.output).resolve()
root.mkdir(parents=True, exist_ok=True)
results = []


def directory(name):
    path = root / name
    path.mkdir(mode=0o700)
    return path


def run(path, mode, expected=0):
    began = time.monotonic()
    completed = subprocess.run([binary, str(path), mode], capture_output=True, text=True, timeout=25)
    (root / (path.name + '-' + mode + '.log')).write_text(completed.stdout + completed.stderr)
    assert completed.returncode == expected, (path.name, mode, completed.stdout, completed.stderr)
    state = json.loads(completed.stdout.splitlines()[-1]) if completed.stdout.strip() else {}
    results.append(dict(case=path.name, mode=mode, seconds=time.monotonic() - began, state=state))
    return state


def decoded(path):
    files = list(path.glob('*.mp4'))
    assert len(files) == 1, files
    media = files[0]
    decoded = subprocess.run(['ffmpeg', '-v', 'error', '-xerror', '-i', str(media), '-an', '-f', 'null', '-'],
                             capture_output=True, text=True, timeout=15)
    assert decoded.returncode == 0 and not decoded.stderr, decoded.stderr
    metadata = json.loads(Path(str(media) + '.event.json').read_text())
    assert metadata['sha256'] == hashlib.sha256(media.read_bytes()).hexdigest()
    assert not list(path.glob('*.partial')) and not list(path.glob('*.pending'))
    return media, metadata


normal = directory('normal')
state = run(normal, 'normal')
media, metadata = decoded(normal)
assert state['accepted'] == 2 and state['merged'] == 1 and state['duplicates'] == 1
assert state['missed'] == 0 and metadata['actual_pre_ms'] == 5000
assert int(metadata['end_ns']) >= 125_000_000_000
assert len(metadata['events']) == 2
assert state['queue_peak_bytes'] <= state['queue_limit_bytes']
for mode in ['quota', 'reserve', 'slow', 'write-error']:
    path = directory(mode)
    state = run(path, mode)
    assert state['completed'] == 0 and state['phase'] == 'Error'
    if mode == 'slow': assert state['error'] == 'event_writer_backpressure', state
    assert not list(path.glob('*.mp4')), (mode, state)
    recovered = run(path, 'recover')
    assert recovered['inventory']['ready'] == 0
    assert not list(path.glob('*.partial'))
for stage in ['prepared', 'published', 'catalogued', 'indexed']:
    path = directory('crash-' + stage)
    run(path, 'crash-' + stage, 77)
    state = run(path, 'recover')
    assert state['recovered'] == 1 and state['inventory']['ready'] == 1, state
    decoded(path)
    again = run(path, 'recover')
    assert again['recovered'] == 0 and again['inventory']['ready'] == 1
path = directory('crash-write')
run(path, 'crash-write', 78)
state = run(path, 'recover')
assert state['inventory']['ready'] == 0 and not list(path.glob('*.partial'))
path = directory('tampered-prepared')
run(path, 'crash-prepared', 77)
partial = next(path.glob('*.partial'))
with partial.open('r+b') as stream:
    stream.truncate(16)
state = run(path, 'recover', 1)
assert state['phase'] == 'Error' and not list(path.glob('*.event.json'))
path = directory('orphan')
shutil.copyfile(media, path / 'recording-event-unknown-1.mp4')
state = run(path, 'recover')
assert state['inventory']['ready'] == 0 and state['inventory']['orphan'] == 1
path = directory('missing')
run(path, 'normal')
next(path.glob('*.mp4')).unlink()
state = run(path, 'recover')
assert state['inventory']['ready'] == 0 and state['inventory']['missing'] == 1
if args.index_binary:
    fixture = root / 'one-frame.mp4'
    subprocess.run(['ffmpeg', '-v', 'error', '-i', str(media), '-frames:v', '1', '-c:v', 'copy', '-an', '-y', str(fixture)], check=True)
    index = directory('index-query')
    tested = subprocess.run([str(Path(args.index_binary).resolve()), str(index), str(fixture)], capture_output=True, text=True, timeout=30)
    (root / 'index-query.log').write_text(tested.stdout + tested.stderr)
    assert tested.returncode == 0, tested.stdout + tested.stderr
(root / 'results.json').write_text(json.dumps(results, indent=2))
print('PASS: pre/post-roll, merge, duplicate, decode, quota/reserve/slow/I-O, four commit crashes, '
      'interrupted file, tamper, orphan, missing and idempotent recovery')
