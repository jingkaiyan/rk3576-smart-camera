"""Finite production publish -> SRT wire file -> independent decoded frame count.

Host uses synthetic media. K7 uses media_color_pipeline_probe (camera + silence).
No microphone, network reconfiguration or external service is involved.
"""
import argparse
import json
import os
from pathlib import Path
import re
import signal
import socket
import subprocess
import time
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument('--binary', type=Path, required=True)
parser.add_argument('--backend', choices=('host', 'k7'), default='host')
parser.add_argument('--output', type=Path)
parser.add_argument('--latencies', default='125,500,1000')
parser.add_argument('--capture-only', action='store_true', help='Decode later on a host with FFprobe')
parser.add_argument('--graceful-stop', action='store_true', help='Continuous bounded graceful user stop')
parser.add_argument('--cancel-check', action='store_true', help='Run the C++ settling cancellation probe')
args = parser.parse_args()
args.binary = args.binary.resolve()
temporary = tempfile.TemporaryDirectory(prefix='rk-srt-tail-') if args.output is None else None
if temporary:
    args.output = Path(temporary.name) / 'evidence'
args.output.mkdir(parents=True, exist_ok=False)
results = []

for latency in map(int, args.latencies.split(',')):
    if latency < 1 or latency > 1000:
        raise ValueError('This acceptance campaign covers 1..1000 ms only')
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
        reservation.bind(('127.0.0.1', 0))
        port = reservation.getsockname()[1]
    path = args.output / f'latency-{latency}.ts'
    listener = f'srt://127.0.0.1:{port}?mode=listener&latency={latency}'
    caller = f'srt://127.0.0.1:{port}?mode=caller&latency={latency}'
    env = os.environ.copy()
    env['GST_REGISTRY_1_0'] = str(args.output / f'registry-{latency}.bin')
    subprocess.run(['gst-inspect-1.0', 'srtsrc'], env=env, check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=8)
    with (args.output / f'receiver-{latency}.log').open('w') as receiver_log:
        receiver = subprocess.Popen([
            'gst-launch-1.0', '-q', '-e', 'srtsrc', f'uri={listener}',
            '!', 'filesink',
            f'location={path}', 'sync=false'], stdout=receiver_log, stderr=subprocess.STDOUT,
            env=env)
        try:
            time.sleep(.4)
            if receiver.poll() is not None:
                raise RuntimeError('SRT receiver could not start')
            command = [str(args.binary)]
            if args.cancel_check or args.graceful_stop:
                command += [caller]
            elif args.backend == 'host':
                command += ['publish']
                command += ['host', caller, '1500']
            else:
                command += ['publish', caller]
            began = time.monotonic()
            process = subprocess.run(command, capture_output=True, text=True, timeout=16,
                                     env=env)
            elapsed = time.monotonic() - began
            (args.output / f'publisher-{latency}.log').write_text(process.stdout + process.stderr)
            if process.returncode:
                raise RuntimeError('Production publisher failed')
            # Give the receiving process time to flush its file after disconnection.
            # This does not keep the already-exited sender connection alive.
            time.sleep(.2)
        finally:
            if receiver.poll() is None:
                receiver.send_signal(signal.SIGINT)
            try:
                receiver.wait(timeout=3)
            except subprocess.TimeoutExpired:
                receiver.kill()
                receiver.wait(timeout=3)
    if args.cancel_check:
        match = re.search(r'settling_cancel_ms=(\d+)', process.stdout)
        if not match or int(match[1]) >= 500:
            raise RuntimeError('Missing timely cancellation from Settling')
        results.append(dict(latency_ms=latency, settling_cancel_ms=int(match[1]), accepted=True))
        continue
    label = 'video_buffers'
    match = re.search(rf'{label}=(\d+)', process.stdout)
    if not match or int(match[1]) < 20:
        raise RuntimeError('Missing authoritative encoded frame count')
    result = dict(latency_ms=latency, encoded_frames=int(match[1]),
                  publisher_elapsed_s=round(elapsed, 3), wire_file=path.name,
                  microphone=False)
    if not args.capture_only:
        decoded = subprocess.run([
            'ffprobe', '-v', 'error', '-count_frames', '-select_streams', 'v:0',
            '-show_entries', 'stream=nb_read_frames', '-of', 'json', str(path)],
            capture_output=True, text=True, timeout=12, check=True)
        (args.output / f'decoder-{latency}.log').write_text(decoded.stdout + decoded.stderr)
        result['decoded_frames'] = int(json.loads(decoded.stdout)['streams'][0]['nb_read_frames'])
        result['decoder_errors'] = bool(decoded.stderr.strip())
        result['accepted'] = (result['decoded_frames'] == result['encoded_frames']
                              and not result['decoder_errors'])
    results.append(result)

(args.output / 'result.json').write_text(json.dumps(results, indent=2) + '\n')
print(json.dumps(results, indent=2))
if not args.capture_only and not all(item['accepted'] for item in results):
    raise SystemExit(2)
