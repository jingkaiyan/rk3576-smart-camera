"""Bounded offline same-frame GStreamer/MPP experiments; never opens a camera/MIC."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument('--input', required=True, type=Path)
parser.add_argument('--layout', required=True, type=Path)
parser.add_argument('--probe', required=True, type=Path)
parser.add_argument('--output', required=True, type=Path)
parser.add_argument('--matrix', required=True, choices=('bt601', 'bt709'))
args = parser.parse_args()
args.input = args.input.resolve()
args.layout = args.layout.resolve()
args.probe = args.probe.resolve()
args.output = args.output.resolve()
gst = shutil.which('gst-launch-1.0')
if not gst:
    parser.error('gst-launch-1.0 is required')

reference_command = [str(args.probe), '--input', str(args.input), '--layout', str(args.layout),
                     '--matrix', args.matrix, '--range', 'full']
reference = subprocess.run(reference_command, capture_output=True, text=True, timeout=15,
                           check=True)
info = json.loads(reference.stdout)
w, h = info['width'], info['height']
if (w % 4 or info['y_stride'] != w or info['uv_stride'] != w
        or info['uv_offset'] != w * h or info['input_bytes'] != w * h * 3 // 2
        or info['input_bytes'] > 16 * 1024 * 1024):
    parser.error('Replay requires tightly packed NV12 with width multiple of four, at most 16 MiB')
args.output.mkdir(parents=True, exist_ok=False)
(args.output / 'reference-quality.json').write_text(reference.stdout)
(args.output / 'reference.layout').write_bytes(args.layout.read_bytes())
commands = []
results = {}
# Test fixtures only: full-range, BT.709 transfer. Production uses GstVideo API.
source_color = {'bt601': '1:4:5:4', 'bt709': '1:3:5:1'}[args.matrix]
jpeg_color = '1:4:5:4'


def prop(name, value):
    text = str(value)
    if '\n' in text or '\r' in text:
        raise ValueError('Newlines are not supported in GStreamer properties')
    return name + '="' + text.replace('\\', '\\\\').replace('"', '\\"') + '"'


def pipeline(name, elements):
    command = [gst, '-e', '-v', *elements]
    commands.append({'name': name, 'argv': command})
    (args.output / 'commands.json').write_text(json.dumps(commands, indent=2) + '\n')
    with (args.output / (name + '.log')).open('w') as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=20, check=True)


def raw_source(path):
    return ['filesrc', prop('location', path), '!', 'rawvideoparse', 'format=nv12',
            f'width={w}', f'height={h}', 'framerate=30/1',
            'colorimetry=' + source_color]


def target_caps(color):
    return f'video/x-raw,format=NV12,colorimetry=(string){color}'


def compare(name, path):
    if path.stat().st_size != info['input_bytes']:
        raise ValueError('Decoder output is not one expected tight NV12 frame: ' + str(path))
    result = subprocess.run([*reference_command, '--compare', str(path)], capture_output=True,
                            text=True, timeout=15, check=True)
    value = json.loads(result.stdout)
    (args.output / (name + '-comparison.json')).write_text(result.stdout)
    results[name] = value['comparison']


raw = args.output / 'rgb-bridge.nv12'
bridge = ['!', 'videoconvert', '!', 'video/x-raw,format=RGB', '!', 'videoconvert', '!',
          f'video/x-raw,format=I420,colorimetry=(string){jpeg_color}']
pipeline('rgb-bridge', [*raw_source(args.input), *bridge, '!', 'videoconvert', '!',
                        target_caps(source_color), '!', 'filesink', prop('location', raw)])
compare('rgb-bridge', raw)

for name, conversion in (
        ('jpeg-rgb-q75', bridge),
        ('jpeg-yuv-q75', ['!', 'videoconvert', '!',
                          f'video/x-raw,format=I420,colorimetry=(string){jpeg_color}'])):
    jpeg = args.output / (name + '.jpg')
    decoded = args.output / (name + '.nv12')
    pipeline(name + '-encode', [*raw_source(args.input), *conversion, '!', 'jpegenc', 'quality=75',
                                '!', 'filesink', prop('location', jpeg)])
    pipeline(name + '-decode', ['filesrc', prop('location', jpeg), '!', 'jpegparse', '!', 'jpegdec',
                                '!', 'videoconvert', '!', target_caps(source_color), '!',
                                'filesink', prop('location', decoded)])
    compare(name, decoded)

repeated = args.output / 'repeated-input.nv12'
repeated.write_bytes(args.input.read_bytes() * 12)
clip = args.output / 'mpp-4mbps.mp4'
pipeline('mpp-encode', [*raw_source(repeated), '!', 'mpph265enc', 'rc-mode=cbr', 'bps=4000000',
                        'gop=30', '!', 'h265parse', '!', 'mp4mux', '!', 'filesink',
                        prop('location', clip)])
pipeline('mpp-decode', ['filesrc', prop('location', clip), '!', 'qtdemux', '!', 'h265parse', '!',
                        'mppvideodec', 'format=NV12', '!', 'videoconvert', '!',
                        'video/x-raw,format=I420', '!', 'videoconvert', '!',
                        target_caps(source_color), '!', 'multifilesink',
                        prop('location', args.output / 'mpp-frame-%02d.nv12')])
frames = sorted(args.output.glob('mpp-frame-*.nv12'))
if len(frames) != 12:
    raise ValueError(f'Expected 12 decoded MPP frames, got {len(frames)}')
for index, path in enumerate(frames):
    compare(f'mpp-frame-{index:02d}', path)
repeated_hash = hashlib.sha256(repeated.read_bytes()).hexdigest()
repeated.unlink()  # Reproducible repetition; retain hash and source, not redundant bytes.
hashes = {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
          for path in args.output.iterdir() if path.suffix in ('.nv12', '.jpg', '.mp4', '.layout')}
summary = dict(scope='offline same-frame replay, no scaling; not live production or optical IQ acceptance',
               new_capture=False, matrix_hypothesis=args.matrix, range_hypothesis='full',
               input_path=str(args.input), input_sha256=hashlib.sha256(args.input.read_bytes()).hexdigest(),
               repeated_input_sha256=repeated_hash, repeated_frames=12, decoded_frames=len(frames),
               source_colorimetry=source_color, jpeg_target_colorimetry=jpeg_color,
               source_alignment='same saved pixels repeated by this harness; not a live-frame binding',
               results=results, artifact_sha256=hashes)
(args.output / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
print(json.dumps({name: {'y_mae': item['y']['mae'], 'y_psnr': item['y']['psnr_db'],
                         'cb_bias': item['cb']['mean_error'], 'cr_bias': item['cr']['mean_error']}
                  for name, item in results.items()}, indent=2))
