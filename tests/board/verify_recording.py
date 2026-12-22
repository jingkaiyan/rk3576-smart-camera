"""Independent offline MP4 verification; never uses recorder completion as its oracle."""
import argparse
import json
from pathlib import Path
import subprocess


def verify(path):
    probe = subprocess.run(['ffprobe', '-v', 'error', '-show_streams', '-show_frames',
                            '-of', 'json', str(path)], capture_output=True, text=True, timeout=30)
    if probe.returncode or probe.stderr.strip():
        raise ValueError('Container/frame inspection failed: ' + probe.stderr[-1000:])
    data = json.loads(probe.stdout)
    streams = data.get('streams', [])
    if len(streams) != 2 or sorted(s['codec_type'] for s in streams) != ['audio', 'video']:
        raise ValueError('Exactly one video and one audio track are required')
    result = {}
    for stream in streams:
        kind = stream['codec_type']
        if stream['codec_name'] != {'video': 'hevc', 'audio': 'aac'}[kind]:
            raise ValueError('Unexpected codec')
        frames = [f for f in data.get('frames', []) if f['stream_index'] == stream['index']]
        if len(frames) < 10:
            raise ValueError('Insufficient decoded frames for ' + kind)
        timestamps = [float(f['best_effort_timestamp_time']) for f in frames]
        if any(b <= a for a, b in zip(timestamps, timestamps[1:])):
            raise ValueError('Non-increasing decoded timestamps for ' + kind)
        steps = [b - a for a, b in zip(timestamps, timestamps[1:])]
        if max(steps) > .2:
            raise ValueError('Unexpected decoded timeline gap for ' + kind)
        if timestamps[-1] - timestamps[0] < .3:
            raise ValueError('Insufficient decoded duration')
        result[kind] = {'frames': len(frames), 'first_pts': timestamps[0],
                        'last_pts': timestamps[-1], 'maximum_step': max(steps)}
    decode = subprocess.run(['ffmpeg', '-nostdin', '-v', 'error', '-xerror', '-i', str(path),
                             '-map', '0:v:0', '-map', '0:a:0', '-vsync', '0',
                             '-enc_time_base:v', '-1', '-progress', 'pipe:1',
                             '-nostats', '-f', 'null', '-'],
                            capture_output=True, text=True, timeout=30)
    if decode.returncode or decode.stderr.strip():
        raise ValueError('Full software decode failed: ' + decode.stderr[-1000:])
    frame_counts = [int(line.split('=', 1)[1]) for line in decode.stdout.splitlines()
                    if line.startswith('frame=')]
    if not frame_counts or frame_counts[-1] != result['video']['frames']:
        raise ValueError('Full decode video frame count differs from frame inspection')
    return {'file': str(path), 'tracks': result, 'full_decode': True,
            'decoded_video_frames': frame_counts[-1], 'passed': True}


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('file', type=Path)
    args = parser.parse_args()
    print(json.dumps(verify(args.file)))
