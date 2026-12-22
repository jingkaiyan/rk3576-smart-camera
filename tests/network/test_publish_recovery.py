"""Actual GstStream transport failure -> peer available -> recovery -> cancel."""
import argparse
import json
import os
import select
import socket
import subprocess
import time

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True)
args = parser.parse_args()
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
    reservation.bind(('127.0.0.1', 0))
    port = reservation.getsockname()[1]
endpoint = f'srt://127.0.0.1:{port}?mode=caller'
process = subprocess.Popen([args.binary, endpoint], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE)
peer = None
records = []
pending = b''

def wait_phase(target, seconds=10):
    global pending
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if b'\n' in pending:
            line, pending = pending.split(b'\n', 1)
            value = json.loads(line)
            records.append(value)
            assert value['phase'] not in ('Failed', 'Error'), records
            if value['phase'] == target:
                return value
        elif select.select([process.stdout], [], [], .1)[0]:
            part = os.read(process.stdout.fileno(), 4096)
            assert part, ('unexpected EOF', records)
            pending += part
    raise AssertionError(('phase timeout', target, records))

try:
    waiting = wait_phase('Recovering')
    assert waiting['attempts'] == 1 and waiting['retries'] == 1, records
    peer = subprocess.Popen(['gst-launch-1.0', '-q', 'srtsrc',
        f'uri=srt://127.0.0.1:{port}?mode=listener', '!', 'fakesink', 'sync=false'],
        stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    publishing = wait_phase('Publishing')
    assert publishing['attempts'] == 2 and publishing['generation'] > waiting['generation']
    assert publishing['video_buffers'] > 0 and publishing['audio_buffers'] > 0
    peer.terminate()
    peer.communicate(timeout=3)
    peer = None
    waiting = wait_phase('Recovering')
    process.terminate()  # Explicit user cancellation during backoff must not start attempt 3.
    stopped = wait_phase('Stopped', 4)
    assert stopped['attempts'] == 2, records
    stdout, stderr = process.communicate(timeout=4)
    assert process.returncode == 0, stderr.decode(errors='replace')
    print(json.dumps(records, sort_keys=True))
finally:
    for child in (peer, process):
        if child is not None:
            if child.poll() is None:
                child.terminate()
            try:
                child.communicate(timeout=3)
            except subprocess.TimeoutExpired:
                child.kill()
                child.communicate(timeout=3)
