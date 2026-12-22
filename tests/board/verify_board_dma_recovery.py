"""K7 supervised camera/display/SRT fault test. No microphone is opened."""
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import time

ROOT = Path('/srv/rk3576')
OUT = Path(os.environ.get('RK_TEST_OUT', ROOT / 'build/dma-recovery-20261124'))
OUT.mkdir(parents=True, exist_ok=True)
BOARD = 'root@192.168.0.208'
KNOWN = ROOT / 'build/bsp-sdk/artifacts/weak-npu-20261130/board-known-hosts'
SSH_OPTIONS = ['-o', 'ConnectTimeout=8', '-o', 'UserKnownHostsFile=' + str(KNOWN)]
UNIT = 'rk3576-dma-recovery-test.service'
RUNTIME = '/run/rk3576-dma-test'
SOCKET = RUNTIME + '/camera.sock'


def remote(command, check=True):
    result = subprocess.run(['ssh', '-n', *SSH_OPTIONS, BOARD, command], capture_output=True, text=True, timeout=30)
    if check and result.returncode:
        raise RuntimeError(result.stdout + result.stderr)
    return result.stdout


def copy(source, destination):
    subprocess.run(['scp', '-O', *SSH_OPTIONS, str(source), BOARD + ':' + destination], check=True)


def journal():
    return remote('journalctl _SYSTEMD_INVOCATION_ID=' + invocation + ' -o cat --no-pager')


def wait_generation(count):
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        log = journal()
        generations = re.findall(r'event=session_running generation=(\d+)', log)
        if len(generations) >= count:
            pids = {int(role): int(pid) for role, pid in re.findall(r'event=child_start role=(\d+) pid=(\d+)', log)}
            return generations[-1], pids
        if remote('systemctl is-active ' + UNIT, check=False).strip() != 'active':
            raise RuntimeError(log[-8000:])
        time.sleep(0.1)
    raise RuntimeError('Generation did not become ready: ' + journal()[-8000:])


def check_video(epoch, old_capture_pids):
    # Moving NV12 framebuffer IDs prove that the replacement Qt is presenting new frames.
    buffers = set()
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        state = remote('cat /sys/kernel/debug/dri/0/state')
        for plane in re.split(r'(?=plane\[)', state):
            if 'format=NV12' in plane:
                match = re.search(r'\bfb=(\d+)', plane)
                if match and int(match[1]):
                    buffers.add(int(match[1]))
        if len(buffers) >= 3:
            break
        time.sleep(0.17)
    assert len(buffers) >= 3, 'NV12 scanout did not progress'
    snapshot = remote('cat /sys/kernel/debug/dma_buf/bufinfo')
    (OUT / f'epoch-{epoch}-dma-buf.txt').write_text(snapshot)
    for pid in old_capture_pids:
        old_frames = [line for line in snapshot.splitlines()
                      if re.match(r'^3\d{6}\s', line) and f'{pid}-' in line]
        assert not old_frames, 'Retired generation still holds NV12 pool: ' + str(old_frames)
    return sorted(buffers)


def start_receiver(epoch):
    output = OUT / f'epoch-{epoch}.ts'
    log = (OUT / f'epoch-{epoch}-receiver.log').open('w')
    process = subprocess.Popen([
        'ffmpeg', '-hide_banner', '-y', '-probesize', '32768', '-analyzeduration', '1000000',
        '-f', 'mpegts', '-i', 'srt://192.168.0.208:19110?mode=caller&latency=120000&connect_timeout=1500',
        '-c', 'copy', '-f', 'mpegts', str(output)
    ], stdout=log, stderr=subprocess.STDOUT)
    return process, log, output


def stop_receiver(receiver):
    process, log, output = receiver
    try:
        process.wait(timeout=4)
    except subprocess.TimeoutExpired:
        process.terminate()
        process.wait(timeout=5)
    log.close()
    return output


commands = [
    '/opt/rk3576/bin/dma_session-test', SOCKET,
    '--prepare', '/usr/bin/rk3576-camera-mode', 'rearm-online',
    '--capture', '/opt/rk3576/bin/dma_capture_service-test', SOCKET, '0',
    '--consumer', '/opt/rk3576/bin/video_ui', '--source', 'camera', '--camera-profile', '1080p60',
    '--auto-start', '--no-config', '--report', '/tmp/rk3576-dma-recovery-qt.json',
    '--consumer', '/opt/rk3576/bin/stream_service-test', 'publish',
    'srt://0.0.0.0:19110?mode=listener&latency=120'
]
environments = {
    'QT_QPA_PLATFORM': 'eglfs', 'QT_QPA_EGLFS_INTEGRATION': 'eglfs_kms',
    'QT_QPA_EGLFS_KMS_CONFIG': RUNTIME + '/eglfs.json', 'QT_QPA_EGLFS_KMS_ATOMIC': '1',
    'RKROBOT_PREVIEW_BACKEND': 'auto', 'RKROBOT_UNIFIED_ATOMIC': '1',
    'GST_GL_PLATFORM': 'egl', 'GST_GL_API': 'gles2', 'GST_GL_WINDOW': 'gbm',
    'XDG_RUNTIME_DIR': RUNTIME,
}
unit = '[Unit]\nDescription=DMA recovery acceptance\nConflicts=rk3576-display.service\n'
unit += 'After=rk3576-display.service rkaiq_3A.service\nWants=rkaiq_3A.service\n[Service]\nType=simple\n'
unit += '\n'.join('Environment=' + key + '=' + value for key, value in environments.items())
unit += '\nRuntimeDirectory=rk3576-dma-test\nRuntimeDirectoryMode=0700\n'
unit += 'ExecStartPre=/opt/rk3576/bin/display_setup /dev/dri/card0 ' + RUNTIME + '/eglfs.json\n'
unit += 'ExecStart=' + shlex.join(commands) + '\nKillMode=mixed\nTimeoutStopSec=20\nRestart=no\n'
unit_path = OUT / UNIT
unit_path.write_text(unit)
remote('systemctl stop ' + UNIT, check=False)
for name in ['dma_session', 'dma_capture_service', 'stream_service']:
    copy(ROOT / 'build/bsp-display-app' / name, '/opt/rk3576/bin/' + name + '-test')
copy(unit_path, '/run/systemd/system/' + UNIT)
remote('systemctl daemon-reload')
receiver = None
results = []
old_capture_pids = []
try:
    import verify_weak_network as base
    base.OUT = OUT
    base.prepare_camera_route()
    remote('systemctl start ' + UNIT)
    invocation = remote('systemctl show -p InvocationID --value ' + UNIT).strip()
    frozen = os.environ.get('RK_TEST_FROZEN_CONSUMERS') == '1'
    faults = ([('pause', 1), ('pause', 2)] if frozen
              else [('kill', 1), ('kill', 0), ('kill', 2)]) + [('none', None)]
    for epoch, (action, fault) in enumerate(faults, 1):
        generation, pids = wait_generation(epoch)
        receiver = start_receiver(epoch)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if receiver[2].exists() and receiver[2].stat().st_size > 300000:
                break
            if receiver[0].poll() is not None:
                raise RuntimeError((OUT / f'epoch-{epoch}-receiver.log').read_text())
            time.sleep(0.1)
        assert receiver[2].exists() and receiver[2].stat().st_size > 300000, 'SRT did not resume'
        scanout = check_video(epoch, old_capture_pids)
        result = dict(epoch=epoch, generation=generation, pids=pids, nv12_framebuffers=scanout,
                      transport_bytes=receiver[2].stat().st_size, fault_role=fault, action=action)
        results.append(result)
        print('epoch', result, flush=True)
        if fault is None:
            remote('systemctl stop ' + UNIT)
        else:
            # PID came from this invocation's role-start event, not a process-name search.
            result['killed_at_monotonic'] = time.monotonic()
            remote('kill -' + ('STOP' if action == 'pause' else 'KILL') + ' ' + str(pids[fault]))
            old_capture_pids.append(pids[0])
            new_generation, _ = wait_generation(epoch + 1)
            result['generation_recovery_seconds'] = time.monotonic() - result['killed_at_monotonic']
            assert generation != new_generation, 'Pool generation reused after crash'
            assert remote('test ! -d /proc/' + str(pids[0]) + ' && test ! -d /proc/' + str(pids[1])
                          + ' && test ! -d /proc/' + str(pids[2]) + ' && echo retired').strip() == 'retired'
        stop_receiver(receiver)
        receiver = None
    log = journal()
    (OUT / 'board-recovery.log').write_text(log)
    assert log.count('event=restart_scheduled') == len(faults) - 1, log[-8000:]
    if frozen:
        assert log.count('DMA consumer lease deadline exceeded') >= 2, log[-8000:]
    report = json.loads(remote('cat /tmp/rk3576-dma-recovery-qt.json'))
    (OUT / 'qt-final.json').write_text(json.dumps(report, indent=2))
    assert report['drm_preview']['presented_frames'] > 30
    assert report['drm_preview']['unified_atomic']['errors'] == 0
    decode = subprocess.run(['ffmpeg', '-hide_banner', '-v', 'error', '-xerror', '-i', str(OUT / f'epoch-{len(faults)}.ts'),
                             '-an', '-f', 'null', '-'], capture_output=True, text=True)
    (OUT / 'final-decode.log').write_text('exit=' + str(decode.returncode) + '\n' + decode.stderr)
    assert decode.returncode == 0, decode.stderr
    (OUT / 'board-results.json').write_text(json.dumps(results, indent=2))
    print('PASS:', 'two frozen hardware consumers' if frozen else 'all three role crashes',
          'recovered; final SRT fully decoded', flush=True)
finally:
    if receiver:
        stop_receiver(receiver)
    if 'invocation' in globals():
        (OUT / 'board-recovery.log').write_text(journal())
    remote('systemctl stop ' + UNIT, check=False)
    base.restore_camera_route()
    print(remote('systemctl is-active rk3576-display.service rkaiq_3A.service'), flush=True)
