#!/usr/bin/env python3
"""Login-only 720p workaround for one verified 7-inch HDMI EDID."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import time

EDID_SHA256 = '521b95fe153a71edd7f151b05813c6555c05d2166812b01e45446811b5f0d598'

def matching_screen():
    for connector in Path('/sys/class/drm').glob('card*-HDMI-A-*'):
        try:
            if (connector/'status').read_text().strip() != 'connected':
                continue
            if hashlib.sha256((connector/'edid').read_bytes()).hexdigest() == EDID_SHA256:
                return True
        except OSError:
            continue
    return False

def main():
    os.environ.setdefault('DISPLAY', ':0')
    os.environ.setdefault('XAUTHORITY', str(Path.home()/'.Xauthority'))
    check = '--check' in sys.argv
    for _ in range(1 if check else 20):
        if matching_screen():
            query = subprocess.run(['xrandr', '--query'], capture_output=True, text=True, timeout=5)
            if query.returncode == 0 and any(line.startswith('HDMI-1 connected') for line in query.stdout.splitlines()):
                command = ['xrandr', '--output', 'HDMI-1', '--set', 'color_format', 'rgb',
                           '--set', 'color_depth', '24bit', '--mode', '1280x720', '--rate', '60']
                if check:
                    print('Matched known screen; planned command: ' + ' '.join(command))
                    return 0
                result = subprocess.run(command, capture_output=True, text=True, timeout=10)
                print('Small HDMI 720p compatibility profile: ' + ('applied' if result.returncode == 0 else result.stderr.strip()))
                return result.returncode
        if not check:
            time.sleep(0.5)
    print('Known small HDMI screen not present; display configuration unchanged')
    return 0

if __name__ == '__main__':
    raise SystemExit(main())
