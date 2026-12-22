"""Real SD event writer: bounded failures and crash-commit recovery, no camera/MIC."""
import json
import os
from pathlib import Path
import subprocess
import uuid
import verify_weak_network as board

root = Path('/srv/rk3576')
out = Path(os.environ.get('RK_TEST_OUT', root / 'build/stage3-events-20261202/sd-storage'))
out.mkdir(parents=True, exist_ok=True)
board.OPTIONS = ['-o', 'ConnectTimeout=8', '-o',
    'UserKnownHostsFile=/srv/rk3576/build/bsp-sdk/artifacts/weak-npu-20261130/board-known-hosts']
base = '/opt/rk3576/event-sd-check-' + uuid.uuid4().hex[:10]
sample = Path(os.environ['RK_HEVC_FIXTURE'])
if not sample.is_file() or not sample.stat().st_size:
    raise ValueError('Expected a non-empty Annex B HEVC sample')
fixture = base + '/fixture.h265'
board.copy(root / 'build/bsp-display-app/event_recording_probe', '/opt/rk3576/bin/event_recording_probe-test')
board.remote('mkdir -m 700 ' + base)
board.copy(sample, fixture)
results = []


def run(case, mode, expected=0):
    command = '/opt/rk3576/bin/event_recording_probe-test ' + base + '/' + case + ' ' + mode + ' ' + fixture
    tested = subprocess.run(['ssh', '-n', *board.OPTIONS, board.BOARD, command],
        capture_output=True, text=True, timeout=30)
    (out / (case + '-' + mode + '.log')).write_text(tested.stdout + tested.stderr)
    assert tested.returncode == expected, (case, mode, tested.returncode, tested.stdout, tested.stderr)
    state = json.loads(tested.stdout.splitlines()[-1]) if tested.stdout.strip() else {}
    results.append(dict(case=case, mode=mode, state=state))
    print(case, mode, 'PASS', flush=True)
    return state


state = run('normal', 'normal')
assert state['completed'] == 1 and state['recent'][0]['actual_pre_ms'] == 5000
artifact = state['recent'][0]['artifact']
for suffix in ['', '.event.json']:
    subprocess.run(['scp', '-O', *board.OPTIONS, board.BOARD + ':' + base + '/normal/' + artifact + suffix,
        str(out / (artifact + suffix))], stdin=subprocess.DEVNULL, check=True)
decoded = subprocess.run(['ffmpeg', '-v', 'error', '-xerror', '-i', str(out / artifact),
    '-vsync', '0', '-enc_time_base', '-1', '-an', '-f', 'null', '-'], capture_output=True, text=True)
assert decoded.returncode == 0 and not decoded.stderr, decoded.stderr
for mode in ['quota', 'reserve', 'write-error', 'slow']:
    state = run(mode, mode)
    assert state['completed'] == 0 and state['phase'] == 'Error'
    recovered = run(mode, 'recover')
    assert recovered['inventory']['ready'] == 0 and not recovered['recent']
for point in ['write', 'prepared', 'published', 'catalogued', 'indexed']:
    case = 'crash-' + point
    run(case, case, 78 if point == 'write' else 77)
    state = run(case, 'recover')
    assert state['inventory']['ready'] == (0 if point == 'write' else 1)
    if point != 'write':
        assert state['recovered'] == 1
        assert run(case, 'recover')['recovered'] == 0
(root / 'build/stage3-events-20261202/sd-storage-location.json').write_text(json.dumps(dict(directory=base)))
(out / 'results.json').write_text(json.dumps(results, indent=2))
print('PASS: real SD quota/reserve/slow/I-O; unfinished and four durable commit windows recovered', flush=True)
