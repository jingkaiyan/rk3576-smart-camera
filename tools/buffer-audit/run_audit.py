"""Bounded metadata-only audit; retain the original sensor driver and kernel."""
from pathlib import Path
import importlib.util
import json
import os
import subprocess
import sys

STAGE = Path(__file__).resolve().parent
ROOT = STAGE.parents[1]


def main():
    boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    driver = Path('/sys/bus/i2c/devices/8-001a/driver').resolve().name
    if driver != 'imx415':
        raise RuntimeError('Audit expects the unchanged built-in sensor driver')
    subprocess.run(['systemctl', 'stop', 'rk3576-drm-preview.service'],
                   check=True, timeout=85)
    spec = importlib.util.spec_from_file_location(
        'display_controller', ROOT / 'tools/drm_display_session.py')
    controller = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(controller)
    program = os.getenv('RKROBOT_AUDIT_PROGRAM', 'video_ui-buffer-audit')
    if program not in ('video_ui-buffer-audit', 'video_ui-drm'):
        raise RuntimeError('Unexpected audit executable')
    controller.PROGRAM = ROOT / 'build/qt-ui-k7' / program
    os.environ['RKROBOT_BUFFER_AUDIT'] = '1'
    os.environ['LD_PRELOAD'] = str(STAGE / 'drm_buffer_audit.so')
    sys.argv = [str(controller.PROGRAM), '--seconds', os.getenv('RKROBOT_AUDIT_SECONDS', '12'),
                '--camera-profile', '4k30', '--report', str(STAGE / ('fault-ui.json' if os.getenv('RKROBOT_AUDIT_FAIL_DISABLE') == '1' else 'ui-report.json'))]
    result = {'boot_before': boot, 'sensor_driver': driver,
              'audio_requested': False, 'recording_requested': False}
    try:
        result['exit_code'] = controller.main()
    finally:
        result['boot_after'] = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
        (STAGE / ('fault-session-result.json' if os.getenv('RKROBOT_AUDIT_FAIL_DISABLE') == '1' else 'session-result.json')).write_text(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
