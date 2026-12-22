"""Inspect flash/tone landmarks on decoded PTS; no timeline rebasing or correction."""
import argparse
import array
import json
import math
from pathlib import Path
import subprocess


def run(arguments):
    return subprocess.run(arguments, check=True, capture_output=True, timeout=30).stdout


def inspect(path):
    metadata = json.loads(run(['ffprobe', '-v', 'error', '-show_streams', '-show_frames',
                               '-of', 'json', str(path)]))
    frames = metadata['frames']
    video = [f for f in frames if f['media_type'] == 'video']
    audio = [f for f in frames if f['media_type'] == 'audio']
    audio_stream = next(s for s in metadata['streams'] if s['codec_type'] == 'audio')
    if int(audio_stream['sample_rate']) != 48000 or audio_stream['channels'] != 1:
        raise ValueError('Fixture requires mono 48 kHz audio')
    pixels = run(['ffmpeg', '-v', 'error', '-i', str(path), '-map', '0:v:0', '-vsync', '0',
                  '-vf', 'scale=32:24,format=gray', '-f', 'rawvideo', '-'])
    pcm = array.array('h')
    pcm.frombytes(run(['ffmpeg', '-v', 'error', '-i', str(path), '-map', '0:a:0',
                       '-c:a', 'pcm_s16le', '-f', 's16le', '-']))
    if len(pixels) != len(video) * 768 or len(pcm) != sum(int(f['nb_samples']) for f in audio):
        raise ValueError('Decoded data does not match per-frame timing metadata')
    video_marks, audio_marks = [], []
    active = False
    for index, frame in enumerate(video):
        bright = sum(pixels[index * 768:(index + 1) * 768]) / 768 > 180
        if bright and not active:
            video_marks.append(float(frame['best_effort_timestamp_time']) * 1000)
        active = bright
    active = False
    offset = 0
    for frame in audio:
        count = int(frame['nb_samples'])
        for start in range(0, count, 240):
            window = pcm[offset + start:offset + min(start + 240, count)]
            audible = math.sqrt(sum(int(s) ** 2 for s in window) / len(window)) > 3000
            stamp = (float(frame['best_effort_timestamp_time']) + start / 48000) * 1000
            if audible and not active:
                if not audio_marks or stamp - audio_marks[-1] > 200:
                    audio_marks.append(stamp)
            active = audible
        offset += count
    if not video_marks or not audio_marks or len(video_marks) != len(audio_marks):
        raise ValueError('Missing or unmatched fixture landmarks')
    return {'file': str(path), 'video_markers_ms': video_marks, 'audio_markers_ms': audio_marks,
            'audio_minus_video_ms': [a - v for a, v in zip(audio_marks, video_marks)],
            'scope': 'fixture content on file PTS; excludes physical outputs'}


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('file', type=Path)
    args = parser.parse_args()
    print(json.dumps(inspect(args.file)))
