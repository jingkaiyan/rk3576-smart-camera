"""Independent color-signalling acceptance gate; exit 2 for an unaccepted stream."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument('--clip', type=Path, required=True)
parser.add_argument('--matrix', choices=('bt601', 'bt709'), required=True)
parser.add_argument('--range', choices=('full', 'limited'), default='full')
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
ffmpeg, ffprobe = shutil.which('ffmpeg'), shutil.which('ffprobe')
if not ffmpeg or not ffprobe:
    parser.error('Existing FFmpeg/FFprobe with H.265 support required')
args.output.mkdir(parents=True, exist_ok=False)
elementary = args.output / 'elementary.hevc'
with (args.output / 'extract.log').open('w') as log:
    subprocess.run([ffmpeg, '-n', '-hide_banner', '-loglevel', 'error', '-i', str(args.clip),
                    '-map', '0:v:0', '-c:v', 'copy', '-bsf:v', 'hevc_mp4toannexb', '-f', 'hevc',
                    str(elementary)], stdout=log, stderr=subprocess.STDOUT, timeout=20, check=True)
observations = {}
for name, path in (('container', args.clip), ('elementary', elementary)):
    process = subprocess.run([ffprobe, '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                              'stream=codec_name,width,height,color_range,color_space,color_transfer,color_primaries',
                              '-of', 'json', str(path)], capture_output=True, text=True,
                             timeout=20, check=True)
    (args.output / (name + '.json')).write_text(process.stdout)
    streams = json.loads(process.stdout)['streams']
    if len(streams) != 1 or streams[0]['codec_name'] != 'hevc':
        raise ValueError('Expected one H.265 video stream')
    observations[name] = streams[0]
matrix = 'smpte170m' if args.matrix == 'bt601' else 'bt709'
expected = dict(color_range='pc' if args.range == 'full' else 'tv', color_space=matrix,
                color_transfer='bt709', color_primaries=matrix)
failures = [{'source': source, 'field': key, 'expected': value, 'observed': stream.get(key, 'unknown')}
            for source, stream in observations.items() for key, value in expected.items()
            if stream.get(key) != value]
result = dict(accepted=not failures, scope='Explicit color signalling, not image correctness or pixel range conversion',
              expected=expected, observations=observations, failures=failures)
(args.output / 'gate.json').write_text(json.dumps(result, indent=2) + '\n')
print(json.dumps(result, indent=2))
raise SystemExit(2 if failures else 0)
