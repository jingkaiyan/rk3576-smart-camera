"""K7 mode transition, rejected admission and one-shot startup failure rollback. No MIC."""
import json
import os
from pathlib import Path
import subprocess
import time
import verify_weak_network as board

out = Path(os.environ.get('RK_TEST_OUT', '/srv/rk3576/build/stage2-camera-modes'))
out.mkdir(parents=True, exist_ok=True)
board.OPTIONS = ['-o', 'ConnectTimeout=8', '-o',
    'UserKnownHostsFile=/srv/rk3576/build/bsp-sdk/artifacts/weak-npu-20261130/board-known-hosts']
results = []
failure_file = '/run/systemd/system/rk3576-display.service.d/98-mode-fail-once.conf'


def run(name, command, expected=0):
    began = time.monotonic()
    result = subprocess.run(['ssh', '-n', *board.OPTIONS, board.BOARD, command],
        capture_output=True, text=True, timeout=45)
    (out / (name + '.log')).write_text(result.stdout + result.stderr)
    assert result.returncode == expected, (name, result.returncode, result.stdout, result.stderr)
    results.append(dict(case=name, seconds=time.monotonic() - began, exit=result.returncode))
    return result.stdout + result.stderr


try:
    run('home-before', 'rk3576-camera-mode home; rk3576-camera-mode check-home')
    before = board.remote('systemctl show -p MainPID --value rk3576-display.service').strip()
    run('unsupported-mode', 'rk3576-camera-mode full-4k-duplex', 2)
    assert board.remote('systemctl show -p MainPID --value rk3576-display.service').strip() == before
    text = run('second-producer', 'mkdir -p /run/rk3576-mode-test; chmod 700 /run/rk3576-mode-test; '
        '/opt/rk3576/bin/dma_capture_service-fault-test /run/rk3576-mode-test/camera.sock 1', 1)
    assert 'camera already leased' in text
    assert board.remote('systemctl show -p MainPID --value rk3576-display.service').strip() == before
    run('home-after-rejection', 'rk3576-camera-mode check-home')
    run('concurrent', 'rk3576-camera-mode concurrent; rk3576-camera-mode check-concurrent')
    run('home', 'rk3576-camera-mode home; rk3576-camera-mode check-home')
    # Remove this one-shot override before failing. Rollback's daemon-reload
    # therefore sees the real product service, not the deliberately broken one.
    board.remote("printf '%s\\n' '[Service]' \"ExecStartPre=/bin/sh -c 'rm -f "
        + failure_file + "; exit 1'\" > " + failure_file + '; systemctl daemon-reload')
    run('startup-failure', 'rk3576-camera-mode concurrent', 1)
    run('rollback-ready', 'rk3576-camera-mode check-home')
    text = board.remote('journalctl -k -b -o cat --no-pager')
    (out / 'kernel-after.log').write_text(text)
    assert not any(marker in text for marker in ['WARNING:', 'Oops:', 'file count is 0', 'BUG:'])
    (out / 'results.json').write_text(json.dumps(results, indent=2))
    print('PASS: actual routes, exclusive ownership, unsupported mode rejection and startup rollback')
finally:
    board.remote('rm -f ' + failure_file + '; systemctl daemon-reload', check=False)
    board.remote('rk3576-camera-mode home')
