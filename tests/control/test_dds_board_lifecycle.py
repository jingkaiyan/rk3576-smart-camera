"""Opt-in actual K7 DDS cancellation/lease tests with synthetic network input."""
import json
import os
import subprocess
import time
import uuid

from test_dds_cross_board import ROOT, STAGE, call


def wait_final(epoch, task):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        state = call('get', epoch, task_id=task, runtime_epoch=epoch)
        assert state['ok'], state
        if state['state'] in ('Completed', 'Cancelled', 'Failed', 'Interrupted'):
            return state
        time.sleep(.05)
    raise AssertionError('Board task did not clean up within deadline')


def main():
    status = call('status')
    assert status['ok'] and status['backend'] == 'k7_srt_pull', status
    epoch = status['runtime_epoch']
    env = dict(os.environ)
    env['LD_LIBRARY_PATH'] = str(ROOT / 'build/host-gst-dev/usr/lib/x86_64-linux-gnu')
    env['ASAN_OPTIONS'] = 'detect_leaks=0'
    result = {'passed': False, 'scope': 'actual K7 owner; synthetic SRT audio/video only'}
    started = None
    with (STAGE / 'lifecycle-publisher.log').open('w') as log:
        sender = subprocess.Popen([
            str(ROOT / 'build/control-media-host/media_stream'), 'publish', 'host',
            'srt://0.0.0.0:19113?mode=listener&latency=100', '20000'],
            stdout=log, stderr=subprocess.STDOUT, env=env)
        try:
            time.sleep(.7)
            assert sender.poll() is None, 'Synthetic publisher exited'
            started = call('start', epoch, request_id=uuid.uuid4().hex,
                           ttl_ms=10000, arguments={'duration_ms': 6000})
            assert started['ok'], started
            task = started['task_id']
            cancelled = call('cancel', epoch, task_id=task, runtime_epoch=epoch)
            assert cancelled['ok'], cancelled
            final_cancel = wait_final(epoch, task)
            assert final_cancel['state'] == 'Cancelled', final_cancel
            started = call('start', epoch, request_id=uuid.uuid4().hex,
                           ttl_ms=10000, lease_ms=400, arguments={'duration_ms': 6000})
            assert started['ok'] and started['task_id'] != task, started
            task = started['task_id']
            final_expiry = wait_final(epoch, task)
            assert final_expiry['state'] == 'Failed', final_expiry
            assert final_expiry['task_error'] == 'LeaseExpired', final_expiry
            # Admission after the terminal event proves the cancelled/expired
            # backend released its single active task slot.
            started = call('start', epoch, request_id=uuid.uuid4().hex,
                           ttl_ms=10000, arguments={'duration_ms': 1000})
            assert started['ok'], started
            recovered = wait_final(epoch, started['task_id'])
            assert recovered['state'] == 'Completed', recovered
            stream = recovered['streaming']
            assert stream['video_buffers'] > 0 and stream['audio_buffers'] > 0, recovered
            result.update(passed=True, cancelled=final_cancel,
                          lease_expired=final_expiry, recovered=recovered)
        finally:
            if started and not result['passed']:
                try:
                    call('cancel', epoch, task_id=started['task_id'], runtime_epoch=epoch)
                except (AssertionError, subprocess.SubprocessError):
                    pass
            if sender.poll() is None:
                sender.terminate()
                try:
                    sender.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    sender.kill()
                    sender.wait(timeout=3)
            (STAGE / 'board-lifecycle-result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(result))


if __name__ == '__main__':
    main()
