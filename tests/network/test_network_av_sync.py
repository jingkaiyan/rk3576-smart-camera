"""Preserve flash/tone offsets through real SRT and SharedVideoSource consumers."""
import argparse
import json
from pathlib import Path
import socket
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True)
parser.add_argument('--fixture-binary', required=True)
parser.add_argument('--k7', action='store_true')
parser.add_argument('--srt-timing', choices=['pcr', 'pts'], default='pcr')
parser.add_argument('--evidence-dir')
parser.add_argument('--marker-interval-ms', type=int, default=2000)
parser.add_argument('--single-offset', type=int, choices=[-120, 0, 120])
args = parser.parse_args()
backend = ['--k7'] if args.k7 else []

def stop(process):
    if process is not None and process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=4)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()

with tempfile.TemporaryDirectory(prefix='rk3576-network-av-') as temporary:
    base = Path(args.evidence_dir) if args.evidence_dir else Path(temporary)
    base.mkdir(parents=True, exist_ok=True)
    references = {}
    selected_offsets = (args.single_offset,) if args.single_offset is not None else (0, 120, -120)
    if not 2000 <= args.marker_interval_ms <= 60000:
        raise ValueError('marker interval must be 2000..60000 ms')
    for offset in selected_offsets:
        fixture = base / f'fixture-{offset}.ts'
        run = subprocess.run([args.fixture_binary, *backend, '--offset-ms', str(offset),
                              '--expect-ms', str(offset), '--output', str(fixture), '--marker-interval-ms', str(args.marker_interval_ms)],
                             capture_output=True, text=True, timeout=30)
        if run.returncode:
            raise AssertionError(run.stdout + run.stderr)
        references[offset] = json.loads(run.stdout.splitlines()[-1])
    summary = []
    errors = []
    cases = ((args.single_offset, args.single_offset, True),) if args.single_offset is not None else (
        (0, 0, True), (120, 120, True), (-120, -120, True), (120, 0, False))
    for case, (offset, expected, passed) in enumerate(cases):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
            reservation.bind(('127.0.0.1', 0))
            port = reservation.getsockname()[1]
        ready = Path(temporary) / f'ready-{case}'
        receiver = sender = None
        report = None
        with (base / f'receiver-{case}.log').open('w') as rx_log, \
                (base / f'sender-{case}.log').open('w') as tx_log:
            try:
                receiver = subprocess.Popen(
                    [args.binary, *backend, '--uri',
                     f'srt://127.0.0.1:{port}?mode=listener&latency=80',
                     '--expect-ms', str(expected), '--ready-file', str(ready), '--srt-timing', args.srt_timing, '--marker-interval-ms', str(args.marker_interval_ms)],
                    stdout=rx_log, stderr=subprocess.STDOUT)
                deadline = time.monotonic() + 6
                while not ready.exists() and time.monotonic() < deadline:
                    if receiver.poll() is not None:
                        raise AssertionError('Receiver exited before readiness')
                    time.sleep(0.02)
                if not ready.exists():
                    raise AssertionError('Receiver readiness deadline exceeded')
                sender = subprocess.Popen(
                    ['gst-launch-1.0', '-q', 'filesrc',
                     f'location={base / f"fixture-{offset}.ts"}', '!', 'tsparse',
                     'set-timestamps=true', 'alignment=7', '!', 'srtsink',
                     f'uri=srt://127.0.0.1:{port}?mode=caller&latency=80', 'sync=true'],
                    stdout=tx_log, stderr=subprocess.STDOUT)
                receiver.wait(timeout=2 * args.marker_interval_ms / 1000 + 14)
                rx_log.flush()
                text = (base / f'receiver-{case}.log').read_text()
                lines = [line for line in text.splitlines() if line.startswith('{')]
                if not lines:
                    raise AssertionError(text[-3000:])
                report = json.loads(lines[-1])
                assert (receiver.returncode == 0) == passed and report['passed'] == passed, report
                assert len(report['audio_minus_video_ms']) == 3, report
                assert report['invalid_timestamps'] == report['timestamp_regressions'] == 0, report
                assert report['released_video_subscribers'] == report['released_audio_subscribers'] == 0, report
                if args.srt_timing == 'pts':
                    assert report['timestamp_guard'] and not report['timestamp_fault'], report
                    assert report['timestamp_rejected'] == 0, report
                baseline = references[offset]['audio_minus_video_ms']
                changes = [abs(actual - reference) for actual, reference in
                           zip(report['audio_minus_video_ms'], baseline)]
                # The first landmark is in TS clock acquisition. Keep its full
                # error visible and apply the existing 40 ms content budget.
                # The later two landmarks additionally require 5 ms fidelity.
                delta = max(changes)
                assert delta <= 40.0, (report, references[offset], changes)
                assert max(changes[1:]) <= 5.0, (report, references[offset], changes)
                if args.srt_timing == 'pts':
                    assert delta <= 5.0, (report, references[offset], changes)
                    quantization_ms = 1000.0 / 48000 + 1000.0 / 90000
                    assert report['maximum_audio_overlap_ms'] <= quantization_ms + 1e-6, report
                report['injected_ms'] = offset
                report['maximum_change_from_file_ms'] = delta
                report['startup_change_from_file_ms'] = changes[0]
                report['startup_within_5ms'] = changes[0] <= 5.0
                report['steady_change_from_file_ms'] = max(changes[1:])
                report['expected_acceptance'] = passed
                summary.append(report)
                print(json.dumps(report), flush=True)
            except Exception as error:
                failure = dict(report) if report is not None else {}
                failure.update(injected_ms=offset, expected_acceptance=passed,
                               contract_error=str(error))
                summary.append(failure)
                errors.append(failure)
                print(json.dumps(failure), flush=True)
            finally:
                stop(receiver)
                stop(sender)
    (base / 'summary.json').write_text(json.dumps(summary, indent=2))
    if errors:
        raise SystemExit(f'{len(errors)} network A/V case(s) failed; raw results retained')
