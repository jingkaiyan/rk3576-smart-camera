"""Host C++ DDS client controls the actual K7 C++ network-media task owner."""
import json
import os
from pathlib import Path
import subprocess
import time
import uuid

ROOT = Path('/home/jky/RK3576项目')
STAGE = ROOT / 'build/dds-validation'
STAGE.mkdir(parents=True, exist_ok=True)
CLIENT = ROOT / 'build/dds-control-host/dds_control_client'
CALLER = 'stage3-test'


def call(kind, epoch='', **fields):
    request = dict(schema_version=1, request_id=uuid.uuid4().hex,
                   caller_instance_id=CALLER, command_type=kind)
    request.update(fields)
    args = [str(CLIENT), '--key-file', os.environ['RK_DDS_KEY'],
            '--service', 'stage3', '--address', '192.168.0.190', '--peer', '192.168.0.177']
    if epoch:
        args += ['--epoch', epoch]
    run = subprocess.run(args, input=json.dumps(request), text=True,
                         capture_output=True, timeout=8)
    assert run.returncode == 0, (run.returncode, run.stderr)
    return json.loads(run.stdout)


def main():
    status = call('status')
    assert status['ok'] and status['backend'] == 'k7_srt_pull'
    epoch = status['runtime_epoch']
    env = dict(os.environ)
    env['LD_LIBRARY_PATH'] = str(ROOT / 'build/host-gst-dev/usr/lib/x86_64-linux-gnu')
    env['ASAN_OPTIONS'] = 'detect_leaks=0'
    log = (STAGE / 'synthetic-publisher.log').open('w')
    producer = subprocess.Popen([
        str(ROOT / 'build/control-media-host/media_stream'), 'publish', 'host',
        'srt://0.0.0.0:19113?mode=listener&latency=100', '20000'],
        stdout=log, stderr=subprocess.STDOUT, env=env)
    started = None
    result = {'passed': False, 'scope': 'Ubuntu C++ DDS to K7 C++ SRT pull; synthetic media only'}
    try:
        time.sleep(.7)
        assert producer.poll() is None, 'Synthetic publisher exited'
        request_id = 'board-' + uuid.uuid4().hex
        fields = dict(request_id=request_id, ttl_ms=10000, lease_ms=5000,
                      arguments=dict(duration_ms=3000))
        started = call('start', epoch, **fields)
        assert started['ok'] and not started['replay'], started
        task = started['task_id']
        replay = call('start', epoch, **fields)
        assert replay['replay'] and replay['task_id'] == task
        conflicting = dict(fields, lease_ms=4000)
        assert call('start', epoch, **conflicting)['error'] == 'Conflict'
        renewal = dict(task_id=task, runtime_epoch=epoch, lease_sequence=1)
        renewed = call('renew', epoch, **renewal)
        assert renewed['ok'] and not renewed['replay'], renewed
        duplicate = call('renew', epoch, **renewal)
        assert duplicate['ok'] and duplicate['replay'], duplicate
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            final = call('get', epoch, task_id=task, runtime_epoch=epoch)
            if final.get('state') in ('Completed', 'Failed', 'Cancelled', 'Interrupted'):
                break
            time.sleep(.15)
        assert final['state'] == 'Completed', final
        stream = final.get('streaming', {})
        assert stream.get('video_buffers', 0) > 0 and stream.get('audio_buffers', 0) > 0, final
        result.update(passed=True, epoch=epoch, task_id=task, duplicate_no_second_task=True,
                      parameter_conflict_rejected=True, renewal_and_duplicate_passed=True,
                      final=final)
    finally:
        if started and not result['passed']:
            try:
                call('cancel', epoch, task_id=started['task_id'], runtime_epoch=epoch)
            except Exception:
                pass
        if producer.poll() is None:
            producer.terminate()
            try:
                producer.wait(timeout=5)
            except subprocess.TimeoutExpired:
                producer.kill()
                producer.wait(timeout=3)
        log.close()
        (STAGE / 'cross-board-result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(result))


if __name__ == '__main__':
    main()
