"""Executable PCM and JSON event contract; no microphone access."""
import argparse
import json
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True)
args = parser.parse_args()
for size in (0, 1, 479, 480, 481, 1003, 48000):
    for denoise in (False, True):
        result = subprocess.run([args.binary] + (['--denoise'] if denoise else []),
                                input=bytes(size * 2), capture_output=True, timeout=10)
        assert result.returncode == 0, result.stderr.decode()
        events = [json.loads(line) for line in result.stdout.splitlines()]
        assert len(events) == 1, events
        summary = events[0]
        assert summary['event'] == 'summary'
        assert summary['samples'] == size
        assert summary['frames'] == (size + 479) // 480
        assert summary['voice_frames'] == 0
        assert summary['denoise'] == denoise
        lines = result.stderr.decode().splitlines()
        warning = 'warning: The VAD has been replaced by a hack pending a complete rewrite'
        assert all(denoise and line == warning for line in lines), lines
for options, pcm in (([], b'X'), (['--mode', '4'], b''), (['--unknown'], b'')):
    result = subprocess.run([args.binary] + options, input=pcm, capture_output=True, timeout=5)
    assert result.returncode != 0
print('VAD PCM/JSON contract passed')
