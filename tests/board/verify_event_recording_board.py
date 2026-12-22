"""Finite camera + NPU + DRM + shared SRT/event recording acceptance. No MIC."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import time
import uuid
import verify_weak_network as board

root = Path('/srv/rk3576')
out = Path(os.environ.get('RK_TEST_OUT', root / ('build/stage3-events-20261202/board-' + uuid.uuid4().hex[:8])))
out.mkdir(parents=True, exist_ok=True)
board.OPTIONS = ['-o', 'ConnectTimeout=8', '-o',
    'UserKnownHostsFile=/srv/rk3576/build/bsp-sdk/artifacts/weak-npu-20261130/board-known-hosts']
board.OUT = out
unit = 'rk3576-event-acceptance.service'
runtime = '/run/rk3576-event-acceptance'
destination = os.environ.get('RK_TEST_EVENT_DIRECTORY', '/opt/rk3576/qt-event-acceptance-' + uuid.uuid4().hex[:10])
model = '/opt/rk3576/models/yolo26n-rk3576-mixed-384-head/model.rknn'
receiver = None
receiver_log = None
prepared = False
invocation = ''
try:
    env = {'QT_QPA_PLATFORM': 'eglfs', 'QT_QPA_EGLFS_INTEGRATION': 'eglfs_kms',
        'QT_QPA_EGLFS_KMS_CONFIG': runtime + '/eglfs.json', 'QT_QPA_EGLFS_KMS_ATOMIC': '1',
        'RKROBOT_PREVIEW_BACKEND': 'auto', 'RKROBOT_UNIFIED_ATOMIC': '1',
        'GST_GL_PLATFORM': 'egl', 'GST_GL_API': 'gles2', 'GST_GL_WINDOW': 'gbm',
        'XDG_RUNTIME_DIR': runtime, 'RKROBOT_AUDIO_BACKEND': 'alsa',
        'RKROBOT_ALSA_DEVICE': 'plughw:CARD=rockchipes8388,DEV=0', 'LD_LIBRARY_PATH': '/opt/rk3576/lib/vision-rknn'}
    if os.environ.get('RK_TEST_FAST_PERSON') == '1':
        env['RKROBOT_FAST_PERSON'] = '1'
    if os.environ.get('RK_TEST_QSG_RENDER_LOOP') == 'basic':
        env['QSG_RENDER_LOOP'] = 'basic'
    text = '[Unit]\nDescription=Finite event evidence acceptance\nConflicts=rk3576-display.service\n'
    text += 'After=rk3576-display.service rkaiq_3A.service\nWants=rkaiq_3A.service\n[Service]\nType=simple\n'
    text += '\n'.join('Environment=' + key + '=' + value for key, value in env.items())
    text += '\nRuntimeDirectory=rk3576-event-acceptance\nRuntimeDirectoryMode=0700\n'
    text += 'RuntimeMaxSec=210\nTimeoutStopSec=20\nKillMode=mixed\nRestart=no\n'
    text += 'ExecStartPre=/opt/rk3576/bin/display_setup /dev/dri/card0 ' + runtime + '/eglfs.json\n'
    text += 'ExecStart=' + shlex.join(['/opt/rk3576/bin/qt_event_recording_probe-test', destination,
        model, 'srt://192.168.0.190:19121?mode=caller&latency=300',
        *([os.environ['RK_TEST_EVENT_FAULT']] if os.environ.get('RK_TEST_EVENT_FAULT') else
          ['automatic-only'] if os.environ.get('RK_TEST_AUTOMATIC_ONLY') == '1' else [])]) + '\n'
    local_unit = out / unit
    local_unit.write_text(text)
    board.copy(local_unit, '/run/systemd/system/' + unit)
    board.remote('mkdir -p ' + destination + '; chmod 700 ' + destination + '; systemctl daemon-reload')
    full_storage = os.environ.get('RK_TEST_EVENT_FAULT') == 'retention-full'
    if full_storage:
        board.remote('install -d -m 700 ' + shlex.quote(destination + '/events'))
        seed = Path(os.environ['RK_TEST_EVENT_SEED'])
        for path in sorted(seed.iterdir()):
            board.copy(path, destination + '/events/' + path.name)
    receiver_log = (out / 'receiver.log').open('w')
    receiver = subprocess.Popen(['gst-launch-1.0', '-q', '-e', 'srtsrc',
        'uri=srt://0.0.0.0:19121?mode=listener&latency=300', '!', 'filesink',
        'location=' + str(out / 'stream.ts'), 'sync=false'], stdin=subprocess.DEVNULL,
        stdout=receiver_log, stderr=subprocess.STDOUT)
    board.remote('rk3576-camera-mode prepare-online')
    prepared = True
    board.remote('systemctl start ' + unit)
    invocation = board.remote('systemctl show -p InvocationID --value ' + unit).strip()
    ready = False
    began = time.monotonic()
    while time.monotonic() - began < 215:
        state = board.remote('systemctl is-active ' + unit, check=False).strip()
        log = board.remote('journalctl _SYSTEMD_INVOCATION_ID=' + invocation + ' -n 8 -o cat --no-pager')
        samples = [json.loads(line.split('=', 1)[1]) for line in log.splitlines() if line.startswith('event_sample=')]
        capture_ready = (os.environ.get('RK_TEST_EVENT_FAULT') == 'scene-capture' and samples
                         and samples[-1]['ms'] >= 11000 and samples[-1]['received'] > 100)
        if not ready and samples and (capture_ready or samples[-1]['detection'].get('usable')):
            ready = True
            print('READY: real camera, NPU and event prebuffer are active', flush=True)
        if state != 'active':
            break
        time.sleep(.6)
    board.remote('systemctl stop ' + unit, check=False)
    log = board.remote('journalctl _SYSTEMD_INVOCATION_ID=' + invocation + ' -o cat --no-pager')
    (out / 'board.log').write_text(log)
    status = board.remote('systemctl show -p ExecMainStatus --value ' + unit).strip()
    report = json.loads(board.remote('cat ' + destination + '/qt-event-results.json'))
    (out / 'qt-event-results.json').write_text(json.dumps(report, indent=2))
    before = report['before_shutdown']
    events = before['event_recording']
    if os.environ.get('RK_TEST_EVENT_FAULT') == 'scene-capture':
        assert status == '0' and before['publisher']['video_buffers'] > 3000
        print('PASS: unlabelled scene capture ready', flush=True)
    elif os.environ.get('RK_TEST_EVENT_FAULT') == 'playback':
        playback = before['recording']['playback']
        assert status == '0' and playback['video_buffers'] >= 200 and playback['decoder'] == 'mppvideodec', (status, playback)
        assert playback['file_open'] and not events['enabled']
        subprocess.run(['scp', '-O', *board.OPTIONS, board.BOARD + ':' + destination + '/events-panel.png',
            str(out / 'events-panel.png')], stdin=subprocess.DEVNULL, check=True)
        result = dict(playback=playback, events=events)
        (out / 'results.json').write_text(json.dumps(result, indent=2))
        print('PASS: person/time search, Qt event directory and MPP playback of committed event', flush=True)
    elif os.environ.get('RK_TEST_EVENT_FAULT') in {'slow', 'retention-full'}:
        assert status == '0' and events['completed'] == 0 and (events.get('storage_waiting') if full_storage else events['error'] == 'event_writer_backpressure'), (status, events)
        samples = [s for s in report['samples'] if s['event_recording'].get('error') or s['event_recording'].get('storage_waiting')]
        assert len(samples) >= 5, samples
        first, last = samples[0], before
        seconds = (last['probe_ms'] - first['ms']) / 1000
        assert last['probe_ms'] - last['fault_observed_ms'] >= 7900
        assert seconds >= 4.5, seconds
        display = (last['rendered_frames'] - first['rendered_frames']) / seconds
        inference = (last['detection']['frames'] - first['detection']['frames']) / seconds
        baseline_display = None
        capture = (last['received_frames'] - first['received_frames']) / seconds
        if full_storage:
            baseline = [s for s in report['samples'] if s['ms'] < first['ms']
                        and s['publisher'].get('video_buffers', 0) >= 60]
            start, end = baseline[0], baseline[-1]
            baseline_seconds = (end['ms'] - start['ms']) / 1000
            assert baseline_seconds >= 3, baseline_seconds
            baseline_display = (end['rendered_frames'] - start['rendered_frames']) / baseline_seconds
            assert display >= baseline_display * 0.90 and capture >= 55, (baseline_display, display, capture)
            assert (last['publisher']['video_buffers'] - first['publisher']['video_buffers']) / seconds >= 50
        else:
            assert display >= 40
        assert inference >= 20
        assert last['publisher']['video_buffers'] > first['publisher']['video_buffers'] + 150
        assert before['errors'] == 0 and before['camera_pool']['sequence_gaps'] == 0
        if full_storage:
            files = board.remote('cd ' + shlex.quote(destination + '/events') +
                                 ' && sha256sum -- *.mp4 *.event.json').splitlines()
            import hashlib
            expected = {hashlib.sha256(path.read_bytes()).hexdigest() + '  ' + path.name
                        for path in seed.iterdir()}
            assert set(files) == expected, files
        else:
            assert not events['recent']
        assert events['queue_peak_bytes'] <= events['queue_limit_bytes']
        assert report['final']['shared_video_subscribers'] == 0
        result = dict(board_directory=destination, fault='retention_no_space' if full_storage else events['error'], seconds_after_failure=seconds,
            display_fps_before_failure=baseline_display, display_fps_after_failure=display,
            capture_fps_after_failure=capture, inference_fps_after_failure=inference,
            events=events, publisher=before['publisher'], camera_pool=before['camera_pool'])
        (out / 'results.json').write_text(json.dumps(result, indent=2))
        print('PASS: recording refusal isolated; preview/NPU/SRT continued', flush=True)
    else:
        assert status == '0' and events['completed'] >= 1 and not events['error'], (status, events)
        assert before['errors'] == 0 and before['publisher']['video_buffers'] > 60
        assert events['missed'] == 0 and events['invalid'] == 0
        assert report['final']['shared_video_subscribers'] == 0
        assert events['queue_peak_bytes'] <= events['queue_limit_bytes']
        artifacts = []
        for row in events['recent']:
            if row['status'] != 'Ready': continue
            name = row['artifact']
            for suffix in ['', '.event.json']:
                subprocess.run(['scp', '-O', *board.OPTIONS, board.BOARD + ':' + destination + '/events/' + name + suffix,
                                str(out / (name + suffix))], stdin=subprocess.DEVNULL, check=True)
            decoded = subprocess.run(['ffmpeg', '-v', 'error', '-xerror', '-i', str(out / name), '-vsync', '0', '-enc_time_base', '-1', '-an', '-f', 'null', '-'],
                                     capture_output=True, text=True, timeout=25)
            (out / (name + '.decode.log')).write_text(decoded.stderr)
            assert decoded.returncode == 0 and not decoded.stderr, decoded.stderr
            metadata = json.loads((out / (name + '.event.json')).read_text())
            assert metadata['actual_pre_ms'] >= 4900, metadata
            assert int(metadata['end_ns']) >= max(int(e['occurred_ns']) for e in metadata['events']) + 15_000_000_000
            artifacts.append(metadata)
        assert artifacts
        if os.environ.get('RK_TEST_AUTOMATIC_ONLY') == '1':
            kinds = {event['kind'] for row in artifacts for event in row['events']}
            assert kinds and kinds <= {'person', 'motion'}, kinds
        if os.environ.get('RK_TEST_FAST_PERSON') == '1':
            assert events['fast_person_enabled'] and events['fast_person_confirmations'] > 0, events
            fast = [e for clip in artifacts for e in clip['events']
                    if e.get('trigger_rule') == 'fast_person']
            assert fast, 'No saved clip contains a fast person confirmation'
            for event in fast:
                delay = int(event['decision_input_ns']) - int(event['occurred_ns'])
                assert event['kind'] == 'person' and 0 < delay < 500_000_000, event
        result = dict(ready=ready, board_directory=destination, events=events,
            detection=before['detection'], publisher=before['publisher'], camera_pool=before['camera_pool'],
            received=before['received_frames'], rendered=before['rendered_frames'], artifacts=artifacts)
        (out / 'results.json').write_text(json.dumps(result, indent=2))
        print('PASS: event clips decoded; SRT, NPU and preview progressed; bounded queue; subscribers retired', flush=True)

finally:
    board.remote('systemctl stop ' + unit, check=False)
    if receiver:
        receiver.terminate()
        try: receiver.wait(timeout=5)
        except subprocess.TimeoutExpired: receiver.kill(); receiver.wait()
    if receiver_log: receiver_log.close()
    if prepared:
        board.remote('rk3576-camera-mode home')
        print(board.remote('rk3576-camera-mode check-home').strip(), flush=True)
