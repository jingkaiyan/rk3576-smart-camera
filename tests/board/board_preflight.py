#!/usr/bin/env python3
"""Collect board state without starting capture or changing mixer/display settings."""
import argparse
import json
from pathlib import Path
import platform
import shutil
import subprocess


def inspect_command(arguments):
    if shutil.which(arguments[0]) is None:
        return {'available': False, 'command': arguments}
    try:
        result = subprocess.run(arguments, capture_output=True, text=True, timeout=8)
        return {'available': True, 'returncode': result.returncode,
                'stdout': result.stdout, 'stderr': result.stderr}
    except subprocess.TimeoutExpired:
        return {'available': True, 'timeout': True, 'command': arguments}


def collect(binary_dir, camera):
    plugins = ('v4l2src', 'alsasrc', 'audioconvert', 'voaacenc', 'h265parse', 'aacparse',
               'mpph265enc', 'mppvideodec', 'srtsink', 'srtsrc',
               'mpegtsmux', 'tsdemux', 'faad')
    results = {
        'machine': platform.machine(),
        'kernel': platform.release(),
        'os_release': Path('/etc/os-release').read_text(),
        'camera': inspect_command(['v4l2-ctl', '-d', camera, '--all']),
        'capture_devices': inspect_command(['arecord', '-l']),
        'playback_devices': inspect_command(['aplay', '-l']),
        'pulse_sources': inspect_command(['pactl', 'list', 'short', 'sources']),
        'pulse_sinks': inspect_command(['pactl', 'list', 'short', 'sinks']),
        'mixer': inspect_command(['amixer', '-c', '0', 'contents']),
        'camera_users': inspect_command(['fuser', camera]),
        'audio_users': inspect_command(['fuser', '/dev/snd/pcmC0D0c']),
        'plugins': {},
        'binaries': {},
    }
    for plugin in plugins:
        check = inspect_command(['gst-inspect-1.0', plugin])
        # Store only success metadata; a complete plugin dump obscures actionable failures.
        check.pop('stdout', None)
        results['plugins'][plugin] = check
    for name in ('rk3576', 'media_stream'):
        binary = binary_dir / name
        results['binaries'][name] = inspect_command(['ldd', str(binary)])
    failures = []
    if results['machine'] not in ('aarch64', 'arm64'):
        failures.append('target is not ARM64')
    if results['camera'].get('returncode') != 0:
        failures.append('camera query failed')
    for name, check in results['plugins'].items():
        if check.get('returncode') != 0:
            failures.append('plugin unavailable: ' + name)
    for name, check in results['binaries'].items():
        if check.get('returncode') != 0 or 'not found' in check.get('stdout', ''):
            failures.append('binary dependency check failed: ' + name)
    results['blocking_checks'] = failures
    results['note'] = 'Read-only preflight; successful queries do not prove streaming works.'
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary-dir', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--camera', default='/dev/video51')
    args = parser.parse_args()
    report = collect(args.binary_dir.resolve(), args.camera)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')
    print(json.dumps({'report': str(args.output), 'blocking_checks': report['blocking_checks']},
                     ensure_ascii=False))
    return 1 if report['blocking_checks'] else 0


if __name__ == '__main__':
    raise SystemExit(main())
