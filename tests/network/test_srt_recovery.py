"""Live loopback, new receiver generation, decoded source watermark; no camera/audio."""
import argparse
import json
import socket
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True)
args = parser.parse_args()
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
    reservation.bind(('127.0.0.1', 0))
    port = reservation.getsockname()[1]
result = subprocess.run([args.binary, 'software', str(port)],
                        capture_output=True, text=True, timeout=20)
assert result.returncode == 0, result.stdout + result.stderr
data = json.loads(result.stdout)
assert data['source_advanced_without_receiver'] > 5
for name in ('first', 'second'):
    stage = data[name]
    assert stage['decoded_frames'] == 20 and stage['marker_errors'] == 0
    assert stage['first_source'] >= stage['join_source']
    assert stage['max_lag_frames'] <= 30 and stage['first_frame_ms'] <= 5000
    assert stage['stop_ms'] <= 2000
assert data['second']['first_source'] > data['first']['last_source']
print(json.dumps(data, sort_keys=True))
