"""Controlled SRT publisher replacement through the real Qt recovery/recording test."""
import argparse
import json
from pathlib import Path
import socket
import subprocess
import time


def stop(process):
    if process is not None and process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=4)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def wait_stage(path, stage, process):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if path.exists() and json.loads(path.read_text())['stage'] == stage:
            return
        if process.poll() is not None:
            raise RuntimeError(f'Qt exited before stage {stage}')
        time.sleep(.02)
    raise RuntimeError(f'Qt stage {stage} timed out')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--root', required=True, type=Path)
    parser.add_argument('--probe', required=True)
    parser.add_argument('--evidence', required=True, type=Path)
    args = parser.parse_args()
    args.evidence.mkdir(parents=True, exist_ok=True)
    fixture = args.evidence / 'reference.ts'
    binaries = args.root / 'build/qt-ui-k7'
    subprocess.run([str(binaries / 'av_sync_probe'), '--k7', '--output', str(fixture)],
                   check=True, timeout=30, stdout=subprocess.DEVNULL)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
        reservation.bind(('127.0.0.1', 0))
        port = reservation.getsockname()[1]
    checkpoint = args.evidence / 'checkpoint.json'
    checkpoint.unlink(missing_ok=True)
    receiver = sender = None
    with (args.evidence / 'qt.log').open('w') as rx, \
         (args.evidence / 'fault-sender.log').open('w') as tx1, \
         (args.evidence / 'clean-sender.log').open('w') as tx2:
        def publish(jump, output):
            return subprocess.Popen([str(binaries / 'srt_timestamp_fault_sender'),
                '--input', str(fixture), '--uri',
                f'srt://127.0.0.1:{port}?mode=caller&latency=80', '--jump-ms', str(jump)],
                stdout=output, stderr=subprocess.STDOUT)
        try:
            receiver = subprocess.Popen([args.probe, '--external-sender', '--timestamp-fault',
                '--retain-recordings',
                '--checkpoint', str(checkpoint), '--source-uri',
                f'srt://127.0.0.1:{port}?mode=listener&latency=80'],
                cwd=args.root, stdout=rx, stderr=subprocess.STDOUT)
            wait_stage(checkpoint, 0, receiver)
            sender = publish(3000, tx1)
            wait_stage(checkpoint, 2, receiver)
            stop(sender)
            tx1.flush()
            mutation = json.loads([line for line in (args.evidence / 'fault-sender.log')
                                   .read_text().splitlines() if line.startswith('{')][-1])
            assert mutation['injected'] and not mutation['mutation_error'], mutation
            assert (mutation['after_pts_90k'] - mutation['before_pts_90k']) % (1 << 33) == 270000
            sender = publish(0, tx2)
            wait_stage(checkpoint, 20, receiver)
            stop(sender)
            receiver.wait(timeout=15)
            rx.flush()
            lines = (args.evidence / 'qt.log').read_text().splitlines()
            result = json.loads([line for line in lines if line.startswith('{')][-1])
            assert receiver.returncode == 0 and result['completed'], result
            (args.evidence / 'summary.json').write_text(json.dumps(result, indent=2))
            print(json.dumps(result))
        finally:
            stop(sender)
            stop(receiver)


if __name__ == '__main__':
    main()
