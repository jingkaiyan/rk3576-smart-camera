"""Real SRT fanout with recording, healthy observation and blocked subscriber."""
import argparse
import json
from pathlib import Path
import socket
import subprocess
import tempfile
import time
from verify_recording_sync import compare


def stop(process):
    if process is not None and process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=4)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--probe', required=True)
    parser.add_argument('--fixture-binary', required=True)
    parser.add_argument('--sender', required=True)
    parser.add_argument('--evidence-dir', type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='rk-network-record-fanout-') as temporary:
        base = args.evidence_dir or Path(temporary)
        base.mkdir(parents=True, exist_ok=True)
        artifacts = base / 'artifacts'
        artifacts.mkdir(mode=0o700, exist_ok=True)
        reference = base / 'reference.ts'
        ready = base / 'ready'
        ready.unlink(missing_ok=True)
        fixture = subprocess.run([args.fixture_binary, '--output', str(reference)],
                                 capture_output=True, text=True, timeout=30)
        assert fixture.returncode == 0, fixture.stdout + fixture.stderr
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserved:
            reserved.bind(('127.0.0.1', 0))
            port = reserved.getsockname()[1]
        receiver = sender = None
        with (base / 'receiver.log').open('w') as rx, (base / 'sender.log').open('w') as tx:
            try:
                receiver = subprocess.Popen([args.probe, '--uri',
                    f'srt://127.0.0.1:{port}?mode=listener&latency=100',
                    '--directory', str(artifacts), '--ready-file', str(ready)],
                    stdout=rx, stderr=subprocess.STDOUT)
                deadline = time.monotonic() + 5
                while not ready.exists() and receiver.poll() is None and time.monotonic() < deadline:
                    time.sleep(.02)
                rx.flush()
                assert ready.exists(), 'Receiver did not become ready: ' + (base / 'receiver.log').read_text()[-3000:]
                sender = subprocess.Popen([args.sender, '--input', str(reference), '--uri',
                    f'srt://127.0.0.1:{port}?mode=caller&latency=100', '--jump-ms', '0'],
                    stdout=tx, stderr=subprocess.STDOUT)
                receiver.wait(timeout=18)
                rx.flush()
                assert receiver.returncode == 0, (base / 'receiver.log').read_text()[-3000:]
                report = json.loads([line for line in (base / 'receiver.log').read_text().splitlines()
                                     if line.startswith('{')][-1])
                assert report['passed']
                result = compare(artifacts / report['artifact'], reference)
                (base / 'summary.json').write_text(json.dumps({'fanout': report, 'recording': result}, indent=2))
                print(json.dumps(report))
            finally:
                stop(receiver)
                stop(sender)


if __name__ == '__main__':
    main()
