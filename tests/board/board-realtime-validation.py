#!/usr/bin/env python3
"""Bounded board media validation with state restoration and per-run evidence."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import select
import subprocess
import tempfile
import time
import traceback

parser = argparse.ArgumentParser()
parser.add_argument('--backend', choices=('k7-recording', 'k7-publish', 'k7-pull'), required=True)
parser.add_argument('--endpoint')
parser.add_argument('--duration', type=int, default=1500)
parser.add_argument('--label', required=True)
parser.add_argument('--local-playback', action='store_true')
parser.add_argument('--speech-denoise', action='store_true')
parser.add_argument('--speech-vad', action='store_true')
parser.add_argument('--lifecycle', action='store_true')
parser.add_argument('--binary-dir', type=Path)
args = parser.parse_args()
project = Path.home() / 'RK3576项目'
base = args.binary_dir or project / 'build/stage6'
root = project / 'build/board-validation' / args.label
root.mkdir(mode=0o700, exist_ok=False)
loader = importlib.util.spec_from_file_location('client', base / 'tools/control_client.py')
client = importlib.util.module_from_spec(loader)
loader.loader.exec_module(client)
result = {'backend': args.backend, 'passed': False}
process = None
camera_restore = None
mixer_saved = False
counter = 0


def command(arguments, name):
    output = subprocess.run(arguments, text=True, capture_output=True, timeout=12)
    (root / name).write_text(output.stdout + output.stderr)
    return output


def rpc(kind, **extra):
    global counter
    counter += 1
    response = client.exchange(str(root / 'control.sock'), dict(schema_version=1,
        caller_instance_id='board-stage6', request_id=f'q{counter}', command_type=kind, **extra))
    assert response['ok'], response
    return response


try:
    if args.backend != 'k7-pull':
        assert command(['fuser', '/dev/video51', '/dev/snd/pcmC0D0c'], 'users-before.log').returncode == 1
        original = command(['v4l2-ctl', '-d', '/dev/video51', '--get-fmt-video'], 'camera-before.log')
        dimensions = re.search(r'Width/Height\s*:\s*(\d+)/(\d+)', original.stdout)
        pixel = re.search(r"Pixel Format\s*:\s*'([^']+)'", original.stdout)
        assert dimensions and pixel
        camera_restore = 'width=%s,height=%s,pixelformat=%s' % (*dimensions.groups(), pixel.group(1))
        assert command(['alsactl', '-f', str(root / 'alsa-before.state'), 'store', '0'], 'alsa-save.log').returncode == 0
        mixer_saved = True
        command(['amixer', '-c', '0', 'contents'], 'mixer-before.log')
    # No PulseAudio or playback changes are needed when the PCM is already idle.
    arguments = [str(base / 'rk3576'), '--socket', str(root / 'control.sock'), '--backend', args.backend]
    if args.backend == 'k7-recording':
        arguments += ['--artifact-dir', str(root)]
    else:
        assert args.endpoint
        arguments += ['--stream-url', args.endpoint]
    if args.speech_vad:
        arguments += ['--speech-vad', 'on']
    if args.speech_denoise:
        arguments += ['--speech-denoise', 'on']
    if args.local_playback:
        arguments += ['--local-playback', 'on']
    with (root / 'stdout.log').open('w') as stdout, (root / 'stderr.log').open('w') as stderr:
        process = subprocess.Popen(arguments, stdout=stdout, stderr=stderr)
        deadline = time.monotonic() + 8
        while not (root / 'control.sock').exists():
            assert process.poll() is None, 'service exited before ready'
            assert time.monotonic() < deadline, 'service startup timeout'
            time.sleep(.02)
        task = rpc('start', ttl_ms=20000, arguments={'duration_ms': args.duration})
        key = dict(task_id=task['task_id'], runtime_epoch=task['runtime_epoch'])
        deadline = time.monotonic() + 20
        observed_running = False
        while True:
            snapshot = rpc('get', **key)
            if snapshot['state'] == 'Running' and not observed_running:
                observed_running = True
                fds = {}
                for fd in Path(f'/proc/{process.pid}/fd').iterdir():
                    try:
                        fds[fd.name] = os.readlink(fd)
                    except FileNotFoundError:
                        pass
                (root / 'running-fds.json').write_text(json.dumps(fds, indent=2))
            if snapshot['state'] in ('Completed', 'Cancelled', 'Failed'):
                break
            assert time.monotonic() < deadline, snapshot
            time.sleep(.02)
        result['final'] = snapshot
        result['observed_running'] = observed_running
        assert snapshot['state'] == 'Completed', snapshot
        kind = 'recording' if args.backend == 'k7-recording' else 'streaming'
        assert snapshot[kind]['video_buffers'] > 0 and snapshot[kind]['audio_buffers'] > 0
        assert snapshot[kind]['timestamp_errors'] == 0, snapshot
        if args.backend == 'k7-recording':
            result['artifact'] = str(root / snapshot['artifact'])
        if args.speech_vad:
            voice = snapshot[kind]['speech']
            assert voice['enabled'] and voice['eos'] and voice['frames'] > 0, voice
            assert voice['errors'] == 0, voice
        if args.lifecycle:
            assert args.backend == 'k7-recording'
            def wait_task(task_key, states):
                until = time.monotonic() + 15
                while True:
                    value = rpc('get', **task_key)
                    if value['state'] in states:
                        return value
                    assert value['state'] not in ('Failed', 'Cancelled', 'Completed'), value
                    assert time.monotonic() < until, value
                    time.sleep(.02)
            task = rpc('start', ttl_ms=20000, arguments={'duration_ms': 10000})
            key = dict(task_id=task['task_id'], runtime_epoch=task['runtime_epoch'])
            wait_task(key, {'Running'})
            rpc('cancel', **key)
            cancelled = wait_task(key, {'Cancelled'})
            result['cancelled'] = cancelled
            assert not cancelled['recording']['speech']['clip_ready']
            task = rpc('start', ttl_ms=20000, arguments={'duration_ms': 1500})
            key = dict(task_id=task['task_id'], runtime_epoch=task['runtime_epoch'])
            restarted = wait_task(key, {'Completed'})
            result['restarted'] = restarted
            assert restarted['recording']['speech']['eos']
            assert restarted['recording']['speech']['frames'] > 0
            assert restarted['recording']['speech']['errors'] == 0
            assert restarted['recording']['timestamp_errors'] == 0
        result['passed'] = True
except BaseException:
    result['exception'] = traceback.format_exc()
finally:
    if process:
        if process.poll() is None:
            process.terminate()
        try:
            process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            result['passed'] = False
            result['forced_kill'] = True
        result['service_exit'] = process.returncode
        if process.returncode != 0:
            result['passed'] = False
    if mixer_saved:
        restore = command(['alsactl', '-f', str(root / 'alsa-before.state'), 'restore', '0'], 'alsa-restore.log')
        command(['amixer', '-c', '0', 'contents'], 'mixer-after.log')
        result['mixer_restored'] = (root / 'mixer-before.log').read_bytes() == (root / 'mixer-after.log').read_bytes()
        result['passed'] &= restore.returncode == 0 and result['mixer_restored']
    if camera_restore:
        restored = command(['v4l2-ctl', '-d', '/dev/video51', '--set-fmt-video=' + camera_restore], 'camera-restore.log')
        result['camera_restore_code'] = restored.returncode
        result['passed'] &= restored.returncode == 0
    users = command(['fuser', '/dev/video51', '/dev/snd/pcmC0D0c'], 'users-after.log')
    result['capture_devices_idle'] = users.returncode == 1
    result['passed'] &= result['capture_devices_idle']
    (root / 'result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(result, indent=2), flush=True)
raise SystemExit(0 if result['passed'] else 1)
