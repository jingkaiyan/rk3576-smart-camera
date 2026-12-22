"""Disposable real-camera IPC faults followed by fresh healthy generations. No MIC."""
import json
import os
from pathlib import Path
import re
import subprocess
import time
import uuid
import verify_weak_network as board

board.BOARD = os.environ["RK_G1_BOARD"]
board.OUT = Path(os.environ.get('RK_TEST_OUT', '/srv/rk3576/build/g1/lease-faults'))
board.OUT.mkdir(parents=True, exist_ok=True)
board.OPTIONS = ['-o','ConnectTimeout=8','-o','UserKnownHostsFile=' + str(board.KNOWN)]
remote = board.remote
run_id = uuid.uuid4().hex[:10]
runtime = 'rk3576-lease-' + run_id
socket = '/run/' + runtime + '/camera.sock'
units = []
results = []


def log(invocation):
    return remote('journalctl _SYSTEMD_INVOCATION_ID=' + invocation + ' -o cat --no-pager')


def start(name):
    unit = 'rk3576-lease-' + run_id + '-' + name
    units.append(unit)
    remote('systemd-run --unit=' + unit + ' --property=RuntimeMaxSec=20 '
           '--property=RuntimeDirectory=' + runtime + ' --property=RuntimeDirectoryMode=0700 '
           '--property=KillMode=mixed --setenv=RKROBOT_IPC_BUFFERS=8 '
           '/opt/rk3576/bin/dma_capture_service-fault-test ' + socket + ' 0')
    invocation = remote('systemctl show -p InvocationID --value ' + unit).strip()
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        text = log(invocation)
        if 'DMA capture service ready generation=' in text:
            generation = re.search(r'bound generation=(\d+)', text).group(1)
            return unit, invocation, generation
        time.sleep(.1)
    raise RuntimeError('No capture readiness: ' + text)


def finish(unit, invocation, name):
    remote('systemctl stop ' + unit, check=False)
    text = log(invocation)
    (board.OUT / (name + '.log')).write_text(text)
    records = [json.loads(line) for line in text.splitlines() if line.startswith('{"frames":')]
    if len(records) != 1:
        raise RuntimeError('Missing capture retirement counters: ' + text)
    return text, records[0]


try:
    subprocess.run(['cmake', '--build', '/srv/rk3576/build/bsp-display-app', '--target',
                    'dma_lease_fault_probe', 'dma_capture_service', '-j4'], check=True)
    for name in ['dma_lease_fault_probe', 'dma_capture_service']:
        board.copy(Path('/srv/rk3576/build/bsp-display-app') / name,
                   '/opt/rk3576/bin/' + name + '-fault-test')
    board.prepare_camera_route()
    for mode in ['stale', 'duplicate', 'slot', 'sequence', 'crash', 'hang']:
        remote('rk3576-camera-mode rearm-online')
        unit, invocation, old_generation = start(mode)
        began = time.monotonic()
        command = '/opt/rk3576/bin/dma_lease_fault_probe-fault-test ' + socket + ' ' + mode
        probe = subprocess.run(['ssh', '-n', *board.OPTIONS, board.BOARD, command],
                               capture_output=True, text=True, timeout=8)
        (board.OUT / (mode + '-client.log')).write_text(probe.stdout + probe.stderr)
        assert probe.returncode == (55 if mode == 'crash' else 0), probe
        if mode not in ('hang','crash'):
            _, state = finish(unit, invocation, mode)
            counter = dict(duplicate='duplicate_ack',stale='stale_ack').get(mode,'invalid_ack')
            assert state[counter] == 1 and not state['failed'], state
            assert state['delivered'] == state['released'] >= 60, state
            assert not state['stop_leases'], state
            results.append(dict(fault=mode, generation=old_generation, healthy=state))
            (board.OUT / 'results.json').write_text(json.dumps(results, indent=2))
            continue
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if '"failed":true' in log(invocation):
                break
            time.sleep(.1)
        text, failure = finish(unit, invocation, mode)
        elapsed = time.monotonic() - began
        assert failure['failed'], failure
        reason = ('DMA consumer lease deadline exceeded' if mode == 'hang'
                  else 'Consumer disconnected with live DMA leases' )
        assert reason in text, text
        assert not failure['released'] and failure['stop_leases'] > 0, failure
        remote('rk3576-camera-mode rearm-online')
        recovery_unit, recovery_invocation, new_generation = start(mode + '-recovery')
        assert new_generation != old_generation
        recovered = remote('/opt/rk3576/bin/dma_lease_fault_probe-fault-test ' + socket + ' healthy')
        assert 'PASS: healthy session released' in recovered
        _, healthy = finish(recovery_unit, recovery_invocation, mode + '-recovery')
        assert not healthy['failed'] and healthy['delivered'] >= 60, healthy
        assert healthy['delivered'] == healthy['released'] and healthy['capture_buffers'] == 8, healthy
        results.append(dict(fault=mode, accepted_releases_before_retirement=failure['released'],
                            failure_observed_seconds_including_ssh=elapsed,
                            old_generation=old_generation, new_generation=new_generation,
                            healthy=healthy))
        (board.OUT / 'results.json').write_text(json.dumps(results, indent=2))
        print('PASS', mode, 'fresh generation and', healthy['released'], 'returned frames', flush=True)
finally:
    for unit in units:
        remote('systemctl stop ' + unit, check=False)
    board.restore_camera_route()
    print(remote('rk3576-camera-mode check-home').strip(), flush=True)
