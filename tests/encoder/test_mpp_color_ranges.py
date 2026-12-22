"""Board-only coded-range/metadata test using synthetic NV12, no camera/MIC."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument('--plugin-path', type=Path, required=True)
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
args.output = args.output.resolve()
args.output.mkdir(parents=True, exist_ok=False)
gst = shutil.which('gst-launch-1.0')
if not gst:
    parser.error('gst-launch-1.0 required')
env = dict(os.environ, GST_PLUGIN_PATH_1_0=str(args.plugin_path.resolve()),
           GST_REGISTRY_1_0=str(args.output / 'registry.bin'))
env.pop('GST_PLUGIN_PATH', None)
results = []
width, height = 320, 240
frame_bytes = width * height * 3 // 2


def location(path):
    value = str(path)
    if '\n' in value or '\r' in value:
        raise ValueError('Unsupported newline in path')
    return 'location="' + value.replace('\\', '\\\\').replace('"', '\\"') + '"'


def run(name, elements):
    command = [gst, '--no-fault', '-e', '-v', *elements]
    (args.output / (name + '-command.json')).write_text(json.dumps(command) + '\n')
    with (args.output / (name + '.log')).open('w') as log:
        subprocess.run(command, env=env, stdout=log, stderr=subprocess.STDOUT,
                       timeout=15, check=True)


for matrix, matrix_id, primary_id in (('bt601', 4, 4), ('bt709', 3, 1)):
    for label, range_id, levels in (
            ('full', 1, [0, 16, 32, 64, 128, 192, 235, 255]),
            ('limited', 2, [16, 32, 48, 80, 128, 176, 219, 235])):
        name = matrix + '-' + label
        color = f'{range_id}:{matrix_id}:5:{primary_id}'
        source = args.output / (name + '-input.nv12')
        clip = args.output / (name + '.h265')
        decoded = args.output / (name + '-all.nv12')
        row = b''.join(bytes([value]) * (width // 8) for value in levels)
        single = row * height + bytes([128]) * (width * height // 2)
        source.write_bytes(single * 12)
        run(name + '-encode', ['filesrc', location(source), '!', 'rawvideoparse', 'format=nv12',
                              f'width={width}', f'height={height}', 'framerate=30/1',
                              'colorimetry=' + color, '!', 'mpph265enc', 'bps=1000000', 'gop=30',
                              '!', 'h265parse', '!',
                              'video/x-h265,stream-format=byte-stream,alignment=au', '!',
                              'filesink', location(clip)])
        run(name + '-decode', ['filesrc', location(clip), '!', 'h265parse', '!', 'mppvideodec',
                              'format=NV12', '!', 'videoconvert', '!', 'video/x-raw,format=I420',
                              '!', 'videoconvert', '!', 'video/x-raw,format=NV12',
                              '!', 'filesink', location(decoded)])
        data = decoded.read_bytes()
        if len(data) != 12 * frame_bytes:
            raise ValueError(name + ': incomplete decoded frames')
        last = data[-frame_bytes:]
        observed = []
        for index, expected in enumerate(levels):
            samples = [last[y * width + x] for y in range(40, 200)
                       for x in range(index * 40 + 12, index * 40 + 28)]
            mean = sum(samples) / len(samples)
            if abs(mean - expected) > 3:
                raise ValueError(f'{name}: unexpected range conversion, level {expected} became {mean}')
            observed.append(mean)
        caps_log = (args.output / (name + '-decode.log')).read_text()
        alternatives = [color] + (['bt709'] if matrix == 'bt709' and label == 'limited' else [])
        decoder_caps = [line for line in caps_log.splitlines()
                        if 'GstMppVideoDec:' in line and 'GstPad:src:' in line]
        if not any(any('colorimetry=(string)' + value in line for value in alternatives)
                   for line in decoder_caps):
            raise ValueError(name + ': decoder colour metadata not preserved')
        (args.output / (name + '-first.nv12')).write_bytes(data[:frame_bytes])
        (args.output / (name + '-last.nv12')).write_bytes(last)
        results.append(dict(matrix=matrix, range=label, colorimetry=color, frames=12,
                            expected_levels=levels, observed_levels=observed,
                            decoded_sha256=hashlib.sha256(data).hexdigest(),
                            range_conversion_detected=False, raw_caps_checked=True))
        source.write_bytes(single)
        decoded.unlink()
(args.output / 'result.json').write_text(json.dumps(results, indent=2) + '\n')
print(json.dumps(results, indent=2))
