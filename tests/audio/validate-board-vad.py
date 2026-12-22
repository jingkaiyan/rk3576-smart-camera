"""Board-only VAD verification; returns boundaries and counters, never audio."""
import array
import json
from pathlib import Path
import subprocess
import time
import wave

project = Path(__file__).resolve().parents[2]
binary = project / 'build/voice-vad/speech_vad_pcm'
root = project / 'build/vad'
root.mkdir(mode=0o700, exist_ok=True)
binary.chmod(0o755)
report = {}


def run(label, pcm, denoise=False):
    arguments = [str(binary)] + (['--denoise'] if denoise else [])
    result = subprocess.run(arguments, input=pcm, capture_output=True, timeout=12)
    (root / (label + '.jsonl')).write_bytes(result.stdout)
    (root / (label + '.stderr')).write_bytes(result.stderr)
    assert result.returncode == 0, result.stderr.decode()
    events = [json.loads(line) for line in result.stdout.splitlines()]
    summary = events[-1]
    assert summary['event'] == 'summary'
    assert summary['samples'] == len(pcm) // 2
    report[label] = dict(summary=summary, boundaries=events[:-1])
    return events


run('silence', bytes(48000 * 2))
assert report['silence']['summary']['voice_frames'] == 0
assert not report['silence']['boundaries']
run('partial-tail', bytes(2 * 1003), True)
assert report['partial-tail']['summary']['frames'] == 3
bad = subprocess.run([str(binary)], input=b'X', capture_output=True, timeout=5)
assert bad.returncode != 0
report['odd_pcm_rejected'] = True
import os
source = Path(os.environ['RK_VAD_WAV'])
with wave.open(str(source), 'rb') as recording:
    assert recording.getsampwidth() == 2 and recording.getframerate() == 48000
    channels = recording.getnchannels()
    samples = array.array('h', recording.readframes(recording.getnframes()))
    pcm = samples[::channels].tobytes()
run('existing-speech-raw', pcm)
run('existing-speech-denoised', pcm, True)

saved = False
capture = vad = None
try:
    users = subprocess.run(['fuser', '/dev/snd/pcmC0D0c'], capture_output=True)
    assert users.returncode == 1, 'MIC already in use'
    state = root / 'alsa-before.state'
    subprocess.run(['alsactl', '-f', str(state), 'store', '0'], check=True, capture_output=True)
    saved = True
    before = subprocess.check_output(['amixer', '-c', '0', 'contents'])
    arguments = ['gst-launch-1.0', '-q', 'alsasrc', 'device=hw:CARD=rockchipes8388,DEV=0',
                 'num-buffers=40', 'blocksize=9600', '!',
                 'audio/x-raw,format=S16LE,rate=48000,channels=2', '!', 'audioconvert', '!',
                 'audioresample', '!', 'audio/x-raw,format=S16LE,rate=48000,channels=1', '!',
                 'fdsink', 'fd=1', 'sync=false']
    with (root / 'live-capture.log').open('w') as capture_log, (root / 'live-vad.stderr').open('w') as vad_log:
        capture = subprocess.Popen(arguments, stdout=subprocess.PIPE, stderr=capture_log)
        vad = subprocess.Popen([str(binary), '--denoise'], stdin=capture.stdout,
                               stdout=subprocess.PIPE, stderr=vad_log)
        capture.stdout.close()
        output, _ = vad.communicate(timeout=12)
        assert vad.returncode == capture.wait(timeout=4) == 0
        (root / 'live.jsonl').write_bytes(output)
        events = [json.loads(line) for line in output.splitlines()]
        assert events[-1]['samples'] > 0
        report['live'] = dict(summary=events[-1], boundaries=events[:-1])
finally:
    for process in (capture, vad):
        if process and process.poll() is None:
            process.kill()
            process.wait()
    if saved:
        subprocess.run(['alsactl', '-f', str(root / 'alsa-before.state'), 'restore', '0'],
                       check=True, capture_output=True)
        after = subprocess.check_output(['amixer', '-c', '0', 'contents'])
        report['mixer_restored'] = before == after
        assert report['mixer_restored']
    report['mic_idle'] = subprocess.run(['fuser', '/dev/snd/pcmC0D0c'], capture_output=True).returncode == 1
    assert report['mic_idle']
report['passed'] = True
(root / 'result.json').write_text(json.dumps(report, indent=2))
print(json.dumps(report, indent=2), flush=True)
