#!/usr/bin/env python3
"""Validate one local HOST fixture MP4, using ffprobe/ffmpeg as diagnostic tools.

File timeline consistency is not a measurement of real sensor/audio sync.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess


def validate(path):
    path = Path(path).resolve(strict=True)
    if not path.is_file() or path.suffix.lower() != '.mp4' or not 0 < path.stat().st_size <= 64*1024*1024:
        raise ValueError('expected a nonempty local MP4 fixture no larger than 64 MiB')
    probe = subprocess.run(['ffprobe', '-v', 'error', '-show_streams', '-show_packets',
                            '-show_format', '-of', 'json', str(path)],
                           capture_output=True, text=True, timeout=15, check=True)
    data = json.loads(probe.stdout)
    if len(data['streams']) != 2:
        raise ValueError('expected exactly one video and one audio stream')
    streams = {s['codec_type']: s for s in data['streams']}
    video, audio = streams['video'], streams['audio']
    if video['codec_name'] != 'hevc' or audio['codec_name'] != 'aac':
        raise ValueError('expected H.265/AAC')
    if (video['width'], video['height']) != (320, 240) or audio['channels'] != 1 or audio['sample_rate'] != '48000':
        raise ValueError('unexpected host fixture caps')
    # ffprobe 4.4 does not report extradata_size. Request the actual stream
    # initialization data separately, without dumping every compressed packet.
    initialization = json.loads(subprocess.check_output([
        'ffprobe', '-v', 'error', '-show_entries', 'stream=index,extradata,extradata_size',
        '-show_data', '-of', 'json', str(path)], text=True, timeout=15))
    initialized = {s['index']: bool(s.get('extradata_size') or s.get('extradata'))
                   for s in initialization['streams']}
    if not initialized.get(video['index']) or not initialized.get(audio['index']):
        raise ValueError('missing codec initialization data')
    packet_counts = {}
    for stream in data['streams']:
        packets = [p for p in data['packets'] if p['stream_index'] == stream['index']]
        if not packets:
            raise ValueError('stream has no packets')
        for field in ('pts_time', 'dts_time'):
            times = [float(p[field]) for p in packets]
            if not all(a < b for a, b in zip(times, times[1:])):
                raise ValueError(f'non-monotonic {field} in {stream["codec_type"]}')
        packet_counts[stream['codec_type']] = len(packets)
    end_difference = (float(video.get('start_time', 0)) + float(video['duration']) -
                      float(audio.get('start_time', 0)) - float(audio['duration']))
    if abs(end_difference) >= .15:
        raise ValueError('synthetic stream end-time difference exceeds fixture tolerance')
    result = subprocess.run(['ffmpeg', '-v', 'error', '-i', str(path), '-f', 'null', '-'],
                            capture_output=True, text=True, timeout=15)
    if result.returncode or result.stderr:
        raise ValueError('full decode failed: ' + result.stderr[:512])
    return {'file': str(path), 'sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
            'bytes': path.stat().st_size, 'source': 'host_synthetic', 'video_codec': 'hevc',
            'audio_codec': 'aac', 'packet_counts': packet_counts,
            'video_duration_seconds': float(video['duration']),
            'audio_duration_seconds': float(audio['duration']),
            'synthetic_end_difference_ms': round(end_difference*1000, 3),
            'full_decode_passed': True, 'real_camera_microphone_sync_measured': False}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('file')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    report = validate(args.file)
    text = json.dumps(report, ensure_ascii=False, indent=2) + '\n'
    if args.output:
        args.output.write_text(text, encoding='utf-8')
    print(text, end='')
