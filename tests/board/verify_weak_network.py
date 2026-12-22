"""K7 SRT uplink/downlink weak-link isolation with real preview and silent recording."""
import json
import os
import sys
from pathlib import Path
import re
import shlex
import statistics
import subprocess
import time
import uuid
from weak_udp_proxy import WeakUdpProxy
from srt_capture import SrtCapture

ROOT = Path('/srv/rk3576')
OUT = Path(os.environ.get('RK_TEST_OUT', ROOT / 'build/weak-network-20261124'))
MODEL = os.environ.get('RK_TEST_NPU_MODEL', '')
POOL_SIZE = int(os.environ.get('RK_TEST_POOL_SIZE', '8'))
if POOL_SIZE not in (8, 10, 12):
    raise ValueError('Pool size must be 8, 10 or 12')
RUN_SECONDS = int(os.environ.get('RK_TEST_SECONDS', '72'))
FAULT_PERIOD = int(os.environ.get('RK_TEST_FAULT_PERIOD', '120'))
if FAULT_PERIOD < 60:
    raise ValueError('Fault period must leave a recovery window')
if not 72 <= RUN_SECONDS <= 900:
    raise ValueError('Test duration must be 72..900 seconds')
UPLINK_ONLY = os.environ.get('RK_TEST_UPLINK_ONLY') == '1'
PULL_ONLY = os.environ.get('RK_TEST_PULL_ONLY') == '1'
if UPLINK_ONLY and PULL_ONLY:
    raise ValueError('Select one video operating mode')
if MODEL and not (UPLINK_ONLY or PULL_ONLY) and os.environ.get('RK_TEST_DUPLEX_STRESS') != '1':
    raise ValueError('NPU regression requires camera-uplink or network-input mode; use RK_TEST_DUPLEX_STRESS=1 for overload measurement')
BOARD = 'root@192.168.0.208'
KNOWN = Path(os.environ.get('RK_BOARD_KNOWN_HOSTS', ROOT / 'build/bsp-sdk/artifacts/sdcard-display/flash-check-20261117/board-known-hosts'))
OPTIONS = ['-o', 'ConnectTimeout=8', '-o', 'UserKnownHostsFile=' + str(KNOWN)]
UNIT = 'rk3576-weak-test.service'
PULL_UNIT = 'rk3576-weak-pull-test.service'
RUNTIME = '/run/rk3576-weak-test'
DEST = os.environ.get('RK_TEST_RECORD_ROOT', '/tmp') + '/rk3576-weak-recordings-' + str(time.time_ns())
INVOCATIONS = {}
TRACE_GAPS = os.environ.get('RK_TEST_TRACE_GAPS') == '1'
TRACE_INSTANCE = 'rk3576-gap-weak-' + uuid.uuid4().hex[:12]
TRACE_PATH = '/sys/kernel/tracing/instances/' + TRACE_INSTANCE
trace_created = False
trace_archived = False


def prepare_gap_trace():
    global trace_created
    if not TRACE_GAPS:
        return
    remote('mkdir ' + TRACE_PATH)
    trace_created = True
    remote('set -eu; t=' + TRACE_PATH + '; echo 0 > $t/tracing_on; '
           'echo mono > $t/trace_clock; echo 8192 > $t/buffer_size_kb; '
           'for e in vb2_buf_done vb2_dqbuf; do '
           'echo "type == 9 || type == 1" > $t/events/vb2/$e/filter; '
           'echo 1 > $t/events/vb2/$e/enable; done; '
           'for e in v4l2_dqbuf v4l2_qbuf; do '
           'echo "minor == 51" > $t/events/v4l2/$e/filter; '
           'echo 1 > $t/events/v4l2/$e/enable; done; '
           'for e in irq_handler_entry irq_handler_exit; do '
           'echo "irq == 83 || irq == 94 || irq == 95 || irq == 96" > $t/events/irq/$e/filter; '
           'echo 1 > $t/events/irq/$e/enable; done; echo 1 > $t/tracing_on')


def trace_capture_scheduler():
    if not TRACE_GAPS:
        return
    trace = remote('cat ' + TRACE_PATH + '/trace')
    tids = set(re.findall(r'-(\d+)\s+\[.*v4l2_dqbuf:', trace))
    if len(tids) != 1:
        raise RuntimeError('Expected one actual capture TID: ' + str(tids))
    tid = next(iter(tids))
    remote('set -eu; t=' + TRACE_PATH + '; '
           'echo "pid == ' + tid + '" > $t/events/sched/sched_wakeup/filter; '
           'echo "prev_pid == ' + tid + ' || next_pid == ' + tid + '" > $t/events/sched/sched_switch/filter; '
           'echo 1 > $t/events/sched/sched_wakeup/enable; '
           'echo 1 > $t/events/sched/sched_switch/enable')
    (OUT / 'trace-meta.json').write_text(json.dumps(dict(instance=TRACE_INSTANCE, tid=int(tid),
        scheduler_scope='enabled after capture TID discovery', buffer_kb_per_cpu=8192)))


def archive_gap_trace():
    global trace_archived
    if not trace_created or trace_archived:
        return
    before = remote('cat ' + TRACE_PATH + '/tracing_on').strip()
    remote('echo 0 > ' + TRACE_PATH + '/tracing_on')
    (OUT / 'video.trace').write_text('# trace_clock: mono\n' + remote('cat ' + TRACE_PATH + '/trace'))
    (OUT / 'trace-stats.txt').write_text(remote('cat ' + TRACE_PATH + '/per_cpu/cpu*/stats'))
    (OUT / 'trace-stop.json').write_text(json.dumps(dict(tracing_on_before_stop=before)))
    trace_archived = True


def remove_gap_trace():
    global trace_created
    if not trace_created:
        return
    archive_gap_trace()
    remote('echo 0 > ' + TRACE_PATH + '/events/enable; rmdir ' + TRACE_PATH)
    trace_created = False



def remote(command, check=True):
    result = subprocess.run(['ssh', '-n', *OPTIONS, BOARD, command], capture_output=True, text=True, timeout=30)
    if check and result.returncode:
        raise RuntimeError(result.stdout + result.stderr)
    return result.stdout


def copy(source, destination):
    subprocess.run(['scp', '-O', *OPTIONS, str(source), BOARD + ':' + destination], check=True)


def read_log(unit):
    invocation = INVOCATIONS[unit]
    return remote('journalctl _SYSTEMD_INVOCATION_ID=' + invocation + ' -o cat --no-pager')


def statuses(log):
    result = []
    for line in log.splitlines():
        if line.startswith('{"event":"stream_status"'):
            result.append(json.loads(line))
    return result


def deploy():
    OUT.mkdir(parents=True, exist_ok=True)
    targets = ['dma_session', 'dma_capture_service', 'stream_service', 'qt_weak_network_probe']
    # Build and deploy the entire IPC cohort from one tree. Never mix a test
    # consumer with the independently installed production capture owner.
    subprocess.run(['cmake', '--build', str(ROOT / 'build/bsp-display-app'),
                    '--target', *targets, '-j4'], check=True)
    for name in targets:
        copy(ROOT / 'build/bsp-display-app' / name, '/opt/rk3576/bin/' + name + '-test')
    commands = ['/opt/rk3576/bin/dma_session-test', RUNTIME + '/camera.sock',
                '--prepare', '/usr/bin/rk3576-camera-mode', 'rearm-online',
                '--capture', '/opt/rk3576/bin/dma_capture_service-test', RUNTIME + '/camera.sock', '0',
                '--consumer', '/opt/rk3576/bin/qt_weak_network_probe-test', DEST,
                *([MODEL, str(RUN_SECONDS)] if MODEL else []),
                ]
    if not PULL_ONLY:
        commands += ['--consumer', '/opt/rk3576/bin/stream_service-test', 'publish',
                     'srt://192.168.0.190:19120?mode=caller&latency=300']
    environment = {'QT_QPA_PLATFORM': 'eglfs', 'QT_QPA_EGLFS_INTEGRATION': 'eglfs_kms',
        'QT_QPA_EGLFS_KMS_CONFIG': RUNTIME + '/eglfs.json', 'QT_QPA_EGLFS_KMS_ATOMIC': '1',
        'RKROBOT_PREVIEW_BACKEND': 'auto', 'RKROBOT_UNIFIED_ATOMIC': '1',
        'GST_GL_PLATFORM': 'egl', 'GST_GL_API': 'gles2', 'GST_GL_WINDOW': 'gbm',
        'XDG_RUNTIME_DIR': RUNTIME,
        'LD_LIBRARY_PATH': '/opt/rk3576/lib/vision-rknn'}
    if TRACE_GAPS:
        environment['RKROBOT_CAPTURE_GAP_TRACE_INSTANCE'] = TRACE_INSTANCE
    environment['RKROBOT_IPC_BUFFERS'] = str(POOL_SIZE)
    unit = '[Unit]\nDescription=Weak network isolation acceptance\nConflicts=rk3576-display.service\n'
    unit += 'After=rk3576-display.service rkaiq_3A.service\nWants=rkaiq_3A.service\n[Service]\nType=simple\n'
    unit += '\n'.join('Environment=' + k + '=' + v for k, v in environment.items())
    unit += '\nRuntimeMaxSec=' + str(RUN_SECONDS + 28) + '\nRuntimeDirectory=rk3576-weak-test\nRuntimeDirectoryMode=0700\n'
    unit += 'ExecStartPre=/opt/rk3576/bin/display_setup /dev/dri/card0 ' + RUNTIME + '/eglfs.json\n'
    unit += 'ExecStart=' + shlex.join(commands) + '\nKillMode=mixed\nTimeoutStopSec=20\nRestart=no\n'
    (OUT / UNIT).write_text(unit)
    copy(OUT / UNIT, '/run/systemd/system/' + UNIT)
    pull = '[Unit]\nDescription=Weak network decoder acceptance\n[Service]\nType=simple\n'
    pull += 'ExecStart=/opt/rk3576/bin/stream_service-test pull "srt://192.168.0.190:19130?mode=caller&latency=300"\n'
    pull += 'KillMode=mixed\nTimeoutStopSec=10\nRestart=no\n'
    (OUT / PULL_UNIT).write_text(pull)
    copy(OUT / PULL_UNIT, '/run/systemd/system/' + PULL_UNIT)
    remote('mkdir -p ' + DEST + '; chmod 700 ' + DEST)
    remote('systemctl daemon-reload')


route_overridden = False


def prepare_camera_route():
    global route_overridden
    remote('rk3576-camera-mode prepare-online')
    route_overridden = True


def restore_camera_route():
    global route_overridden
    if route_overridden:
        remote('rk3576-camera-mode home')
        route_overridden = False


def check_recordings(report, evidence=None):
    evidence = evidence or OUT
    rec = report['final']['recording']
    assert rec['failure_reason'] == '', rec
    assert rec['segments_completed'] >= 2, rec
    assert rec['timestamp_errors'] == 0, rec
    artifacts = []
    for segment in rec['segments']:
        if 'artifact' in segment:
            artifacts.append(segment['artifact'])
    assert len(artifacts) >= 2, rec
    summaries = []
    for index, artifact in enumerate(artifacts):
        file = evidence / f'local-record-{index}.mp4'
        path = artifact if artifact.startswith('/') else DEST + '/' + artifact
        subprocess.run(['scp', '-O', *OPTIONS, BOARD + ':' + path, str(file)], check=True)
        from verify_recording import verify
        verified = verify(file)
        (evidence / f'local-record-{index}-decode.json').write_text(json.dumps(verified, indent=2))
        probe = subprocess.run(['ffprobe', '-v', 'error', '-show_entries',
            'stream=codec_name,r_frame_rate,duration:format=duration', '-of', 'json', str(file)],
            capture_output=True, text=True, check=True)
        summaries.append(json.loads(probe.stdout))
    return summaries


def check_capture(log):
    snapshots = [json.loads(line) for line in log.splitlines() if line.startswith('{"frames":')]
    assert snapshots, 'Capture owner did not publish final counters'
    final = snapshots[-1]
    assert not final['failed'] and final['delivered'] == final['released'], final
    assert final['capture_buffers'] == POOL_SIZE, final
    assert final['credit_skips'] == 0, final
    assert final['device_sequence_gaps'] == 0 and final['delivery_sequence_gaps'] == 0, final
    assert final['sequence_duplicates'] == 0 and final['sequence_backwards'] == 0, final
    return final


def latency_summary(report):
    samples = [s for s in report['samples'] if 8000 <= s['ms'] < RUN_SECONDS * 1000 - 8000]
    def summarize(values):
        valid = sorted(v for v in values if v is not None)
        result = dict(samples=len(valid), unavailable=len(values) - len(valid))
        if valid:
            for label, percentile in [('p50_ms', 50), ('p95_ms', 95), ('p99_ms', 99)]:
                result[label] = valid[(percentile * len(valid) + 99) // 100 - 1]
            result['max_ms'] = valid[-1]
        return result
    return dict(scope='one-second sampled ages; not optical latency or per-frame worst case',
        display_input=summarize([s.get('display_input_age_ms') for s in samples]),
        inference_input=summarize([s['detection'].get('frame_age_ms') for s in samples]),
        sampled_display_pending_max=max((s.get('display_pending', 0) for s in samples), default=0),
        sampled_display_in_flight_max=max((s.get('display_in_flight', 0) for s in samples), default=0))


def check_detection(report):
    if not MODEL:
        return {}
    samples = [s for s in report['samples'] if 8000 <= s['ms'] < RUN_SECONDS * 1000 - 8000]
    assert samples and report['detection_enabled'] and not report['detection_starved'], report
    assert report['max_detection_progress_gap_ms'] <= 500, report
    assert all(s['detection']['usable'] for s in samples), 'Unavailable perception during weak network'
    infer = [(b['detection']['frames'] - a['detection']['frames']) * 1000 / (b['ms'] - a['ms'])
             for a, b in zip(samples, samples[1:])]
    assert statistics.median(infer) >= 28, infer
    assert min(infer) >= 20, infer
    gaps = samples[-1]['capture_pool']['sequence_gaps'] - samples[0]['capture_pool']['sequence_gaps']
    assert gaps == 0, gaps
    return dict(inference_median_fps=statistics.median(infer), inference_minimum_fps=min(infer),
                sampled_frame_age_max_ms=max(s['detection']['frame_age_ms'] + s['detection']['result_age_ms'] for s in samples),
                max_progress_gap_ms=report['max_detection_progress_gap_ms'], capture_gaps=gaps)


def cleanup_run(up, down, receiver, source, source_log):
    errors = []
    def attempt(name, action):
        try:
            action()
        except Exception as error:
            errors.append(dict(action=name, error=str(error)))
    for unit, name in [(PULL_UNIT, 'weak-pull.log'), (UNIT, 'weak-publish.log')]:
        attempt('stop ' + unit, lambda unit=unit: remote('systemctl stop ' + unit, check=False))
        if unit in INVOCATIONS:
            attempt('archive ' + unit, lambda unit=unit, name=name: (OUT / name).write_text(read_log(unit)))
    attempt('archive/remove private trace', remove_gap_trace)
    attempt('restore ISP route', restore_camera_route)
    attempt('verify restored display', lambda: remote('rk3576-camera-mode check-home'))
    for name, fixture in [('up proxy', up), ('down proxy', down), ('receiver', receiver)]:
        attempt(name, fixture.close)
    def stop_source():
        source.terminate()
        try:
            source.wait(timeout=5)
        except subprocess.TimeoutExpired:
            source.kill()
            source.wait(timeout=5)
    attempt('stop fixture source', stop_source)
    attempt('close fixture log', source_log.close)
    if errors:
        (OUT / 'cleanup-errors.json').write_text(json.dumps(errors, indent=2))
    return errors


def verify_pull_mode(source_command):
    """Network-input mode: camera and its recorder are not active video sources."""
    deploy()
    proxy = WeakUdpProxy(19130, ('127.0.0.1', 19131))
    source_log = (OUT / 'pull-source.log').open('w')
    source = subprocess.Popen(source_command, stdout=source_log, stderr=subprocess.STDOUT)
    try:
        prepare_camera_route()
        remote('systemctl stop rk3576-display.service')
        remote('systemctl start ' + PULL_UNIT)
        INVOCATIONS[PULL_UNIT] = remote('systemctl show -p InvocationID --value ' + PULL_UNIT).strip()
        began, last = time.monotonic(), None
        while time.monotonic() - began < 72:
            seconds = time.monotonic() - began
            phase = 'good' if seconds < 10 or seconds >= 42 else 'blackhole' if 24 <= seconds < 32 else 'weak'
            if phase != last:
                proxy.configure(**({} if phase == 'good' else {'blackhole': True} if phase == 'blackhole'
                                  else dict(rate=500000, loss=.02, delay=.02, jitter=.02)))
                print('pull phase', phase, round(seconds, 1), flush=True)
                last = phase
            time.sleep(.5)
        log = read_log(PULL_UNIT)
        (OUT / 'weak-pull.log').write_text(log)
        samples = statuses(log)
        assert 'event=fatal' not in log and max(x['attempt'] for x in samples) > 1
        assert any(x['phase'] == 'Running' and x['video'] > 60 and x['audio'] > 60
                   for x in samples[-8:]), 'Decoder did not resume after network recovery'
        result = dict(mode='network-input', pull_attempts=max(x['attempt'] for x in samples),
                      udp_down=proxy.counts, camera_active=False, local_camera_inference_applicable=False)
        (OUT / 'weak-results.json').write_text(json.dumps(result, indent=2))
        print('PULL PASS', result, flush=True)
    finally:
        remote('systemctl stop ' + PULL_UNIT, check=False)
        proxy.close()
        source.terminate(); source.wait(timeout=5); source_log.close()
        restore_camera_route()


def main():
    if PULL_ONLY:
        verify_pull_mode(['gst-launch-1.0', '-e', 'videotestsrc', 'is-live=true', 'pattern=ball', '!',
            'video/x-raw,format=I420,width=640,height=360,framerate=30/1', '!',
            'x265enc', 'tune=zerolatency', 'speed-preset=ultrafast', 'bitrate=1000', 'key-int-max=30', '!',
            'h265parse', 'config-interval=-1', '!', 'mux.', 'audiotestsrc', 'is-live=true', 'wave=silence', '!',
            'audio/x-raw,rate=48000,channels=1', '!', 'voaacenc', 'bitrate=64000', '!', 'aacparse', '!', 'mux.',
            'mpegtsmux', 'name=mux', 'alignment=7', '!', 'srtsink',
            'uri=srt://0.0.0.0:19131?mode=listener&latency=300', 'wait-for-connection=false',
            'sync=false', 'async=false'])
        return
    deploy()
    up = WeakUdpProxy(19120, ('127.0.0.1', 19121))
    down = WeakUdpProxy(19130, ('127.0.0.1', 19131))
    receiver = SrtCapture(19121, OUT / 'healthy-tail.h265')
    source_log = (OUT / 'pull-source.log').open('w')
    source = subprocess.Popen(['gst-launch-1.0', '-e',
        'videotestsrc', 'is-live=true', 'pattern=ball', '!',
        'video/x-raw,format=I420,width=640,height=360,framerate=30/1', '!',
        'x265enc', 'tune=zerolatency', 'speed-preset=ultrafast', 'bitrate=1000', 'key-int-max=30', '!',
        'h265parse', 'config-interval=-1', '!', 'mux.',
        'audiotestsrc', 'is-live=true', 'wave=silence', '!', 'audio/x-raw,rate=48000,channels=1', '!',
        'voaacenc', 'bitrate=64000', '!', 'aacparse', '!', 'mux.',
        'mpegtsmux', 'name=mux', 'alignment=7', '!', 'srtsink',
        'uri=srt://0.0.0.0:19131?mode=listener&latency=300',
        'wait-for-connection=false', 'sync=false', 'async=false'], stdout=source_log, stderr=subprocess.STDOUT)
    last_phase = None
    observations = []
    try:
        prepare_camera_route()
        prepare_gap_trace()
        time.sleep(.5)
        remote('systemctl start ' + UNIT)
        INVOCATIONS[UNIT] = remote('systemctl show -p InvocationID --value ' + UNIT).strip()
        if not UPLINK_ONLY:
            remote('systemctl start ' + PULL_UNIT)
            INVOCATIONS[PULL_UNIT] = remote('systemctl show -p InvocationID --value ' + PULL_UNIT).strip()
        (OUT / 'invocations.json').write_text(json.dumps(INVOCATIONS, indent=2))
        if TRACE_GAPS:
            time.sleep(1)
            trace_capture_scheduler()
        started = time.monotonic()
        while time.monotonic() - started < RUN_SECONDS + 18:
            elapsed = time.monotonic() - started
            cycle = elapsed % FAULT_PERIOD if RUN_SECONDS > FAULT_PERIOD else elapsed
            phase = 'good' if cycle < 10 or cycle >= 42 else 'blackhole' if 24 <= cycle < 32 else 'weak'
            if phase != last_phase:
                if phase == 'good':
                    up.configure(); down.configure()
                elif phase == 'blackhole':
                    up.configure(blackhole=True); down.configure(blackhole=True)
                else:
                    up.configure(rate=1200000, loss=.02, delay=.02, jitter=.02)
                    down.configure(rate=500000, loss=.02, delay=.02, jitter=.02)
                print('phase', phase, round(elapsed, 1), flush=True)
                observations.append(dict(phase=phase, seconds=elapsed))
                last_phase = phase
            if elapsed >= RUN_SECONDS - 22 and phase == 'good':
                receiver.capture = True
            active = remote('systemctl is-active ' + UNIT, check=False).strip()
            if active != 'active':
                break
            if not PULL_ONLY and elapsed > 7 and receiver.frames == 0:
                raise RuntimeError('No initial video: ' + read_log(UNIT)[-5000:])
            time.sleep(.5)
        archive_gap_trace()
        remote('systemctl stop ' + PULL_UNIT)
        remote('systemctl stop ' + UNIT)
        log = read_log(UNIT)
        pull_log = read_log(PULL_UNIT) if PULL_UNIT in INVOCATIONS else ''
        (OUT / 'weak-publish.log').write_text(log)
        (OUT / 'weak-pull.log').write_text(pull_log)
        assert log.count('event=session_running') == 1, 'Capture session restarted'
        assert 'event=restart_scheduled' not in log, 'Outer supervisor handled an ordinary network outage'
        assert 'event=fatal' not in log and 'event=fatal' not in pull_log
        pub = statuses(log)
        pull = statuses(pull_log)
        assert PULL_ONLY or max(s['retries'] for s in pub) > 0
        assert UPLINK_ONLY or max(s['attempt'] for s in pull) > 1
        assert PULL_ONLY or 'event=network_retry' in log, 'No explicit network retry event'
        assert PULL_ONLY or min(s['bitrate'] for s in pub) < 4000000
        assert PULL_ONLY or any(b['bitrate'] > a['bitrate'] for a, b in zip(pub, pub[1:])), 'No slow bitrate recovery'
        assert PULL_ONLY or max(s['retransmissions'] for s in pub) > 0
        assert UPLINK_ONLY or any(s['phase'] == 'Running' and s['video'] > 60 and s['audio'] > 60
                   for s in pull[-8:]), 'Pull did not resume healthy decoding'
        (OUT / 'receiver-final.json').write_text(json.dumps(dict(
            frames=receiver.frames, healthy_frames=receiver.healthy_frames,
            capture_samples=receiver.capture_samples, nal_types=receiver.nal_types,
            restarts=receiver.restarts, errors=receiver.errors), indent=2))
        assert PULL_ONLY or receiver.healthy_frames > 30
        encoded = remote('cat ' + DEST + '/qt-weak-network.json')
        report = json.loads(encoded)
        (OUT / 'qt-weak-network.json').write_text(encoded)
        samples = report['samples']
        assert all(s['phase'] != 'Error' and s['record_errors'] == '' for s in samples)
        fps = [(b['ms'], (b['rendered'] - a['rendered']) * 1000 / (b['ms'] - a['ms']))
               for a, b in zip(samples, samples[1:]) if b['ms'] > 7000 and b['ms'] < RUN_SECONDS * 1000 - 7000]
        healthy = statistics.median(f for ms, f in fps if ms < 10000)
        weak = statistics.median(f for ms, f in fps if 10000 <= ms < 42000)
        assert weak >= healthy * .8 and min(f for _, f in fps) > 20, fps
        if MODEL:
            assert healthy >= 50 and weak >= 45, (healthy, weak)
        assert len({s['record_bitrate'] for s in samples if s['record_bitrate']}) == 1
        detection = check_detection(report)
        capture = check_capture(log)
        recording = check_recordings(report)
        result = dict(phases=observations, udp_up=up.counts, udp_down=down.counts,
            healthy_preview_fps=healthy, weak_preview_fps=weak, minimum_preview_fps=min(f for _, f in fps),
            publish_retries=max((s['retries'] for s in pub), default=0), pull_attempts=max((s['attempt'] for s in pull), default=0),
            bitrate_min=min((s['bitrate'] for s in pub), default=0), healthy_received_frames=receiver.healthy_frames,
            recordings=recording, detection=detection, capture=capture,
            latency=latency_summary(report))
        (OUT / 'weak-results.json').write_text(json.dumps(result, indent=2))
        print('PASS', result, flush=True)
    finally:
        failed = sys.exc_info()[0] is not None
        errors = cleanup_run(up, down, receiver, source, source_log)
        if errors and not failed:
            raise RuntimeError('Test cleanup failed; see cleanup-errors.json')
    if PULL_ONLY:
        return
    decode = subprocess.run(['ffmpeg', '-hide_banner', '-v', 'error', '-xerror', '-i',
                             str(OUT / 'healthy-tail.h265'), '-f', 'null', '-'], capture_output=True, text=True)
    (OUT / 'healthy-tail-decode.log').write_text(decode.stderr)
    assert decode.returncode == 0, decode.stderr
    

if __name__ == '__main__':
    main()
