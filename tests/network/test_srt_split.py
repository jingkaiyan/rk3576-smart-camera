"""Separate processes: automatically labelled synthetic stream, no shared PTS clock."""
import argparse
import json
import socket
import subprocess
import tempfile
import time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True)
args = parser.parse_args()
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
    reservation.bind(('127.0.0.1', 0))
    port = str(reservation.getsockname()[1])

with tempfile.TemporaryDirectory(prefix='rk-srt-split-') as folder:
    progress = Path(folder) / 'source.jsonl'
    with progress.open('w') as output, (Path(folder) / 'source.log').open('w') as errors:
        sender = subprocess.Popen([args.binary, 'send', 'software', '127.0.0.1', port, '10'],
                                  stdout=output, stderr=errors)
        try:
            def current():
                lines = progress.read_text().splitlines()
                return json.loads(lines[-1])['source_sequence'] if lines else 0

            deadline = time.monotonic() + 3
            while current() < 10:
                assert sender.poll() is None and time.monotonic() < deadline
                time.sleep(.05)
            results = []
            for generation in (1, 2):
                minimum = max(current(), results[-1]['last_source'] + 1 if results else 1)
                result = subprocess.run([args.binary, 'receive', 'software', '127.0.0.1',
                                         port, str(minimum)], capture_output=True, text=True, timeout=7)
                assert result.returncode == 0, result.stdout + result.stderr
                report = json.loads(result.stdout)
                assert report['decoded_frames'] == 20 and report['marker_errors'] == 0, report
                assert report['first_source'] >= minimum, report
                assert not report['lag_measured'] and report['max_lag_frames'] is None
                report['generation'] = generation
                results.append(report)
            # Intentionally impossible source lower bound: must fail, not accept old frames.
            negative = subprocess.run([args.binary, 'receive', 'software', '127.0.0.1',
                                       port, '60000'], capture_output=True, text=True, timeout=7)
            assert negative.returncode != 0 and 'stale/non-monotonic' in negative.stderr, negative.stderr
            sender.wait(timeout=12)
            assert sender.returncode == 0
            assert json.loads(progress.read_text().splitlines()[-1])['stopped']
            print(json.dumps({'receivers': results, 'stale_frame_rejected': True}))
        finally:
            if sender.poll() is None:
                sender.terminate()
                try:
                    sender.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    sender.kill()
                    sender.wait(timeout=3)
