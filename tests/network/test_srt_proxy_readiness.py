"""Exercise real UDP bind/readiness ownership and refusal to overwrite evidence."""
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time


binary = str(Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory(prefix='rk-proxy-ready-') as directory:
    ready = Path(directory) / 'ready'
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
        reservation.bind(('127.0.0.1', 0))
        port = reservation.getsockname()[1]
    command = [binary, str(port), '127.0.0.1', str(port + 1),
               '0', '0', '3000', '0', '0', '0', str(ready)]
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        deadline = time.monotonic() + 2
        while not ready.exists() or ready.read_text() != 'ready\n':
            assert process.poll() is None and time.monotonic() < deadline
            time.sleep(.01)
        assert ready.read_text() == 'ready\n'
    finally:
        process.terminate()
        output, errors = process.communicate(timeout=2)
    assert process.returncode == 0, errors
    assert '"elapsed_ms"' in output
    rejected = subprocess.run(command, capture_output=True, text=True, timeout=2)
    assert rejected.returncode != 0 and ready.read_text() == 'ready\n'
    ready.unlink()
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as occupied:
        occupied.bind(('0.0.0.0', port))
        rejected = subprocess.run(command, capture_output=True, text=True, timeout=2)
        assert rejected.returncode != 0 and not ready.exists()
    # The legacy invocation still works without a readiness path.
    legacy = subprocess.run(command[:7], capture_output=True, text=True, timeout=4)
    assert legacy.returncode == 0 and not ready.exists(), legacy.stderr
print('PASS: ready after bind; exclusive path; busy socket; legacy invocation')
