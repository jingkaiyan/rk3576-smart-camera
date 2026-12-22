"""File-layout, color assumptions and exclusive diagnostic-output contracts."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True)
args = parser.parse_args()

with tempfile.TemporaryDirectory(prefix='rk3576-quality-') as temporary:
    root = Path(temporary)
    source = root / 'red.nv12'
    source.write_bytes(bytes([81] * 4 + [90, 240]))
    base = [args.binary, '--input', str(source), '--width', '2', '--height', '2']

    def run(extra=(), success=True):
        process = subprocess.run([*base, *extra], capture_output=True, text=True, timeout=5)
        assert (process.returncode == 0) == success, process.stdout + process.stderr
        if success:
            return json.loads(process.stdout)
        assert not process.stdout, process.stdout

    original = run()
    assert original['matrix'] is None and original['range'] is None
    assert original['whole']['rgb'] is None
    assert original['neutral_reference'] is None
    run(['--reference', 'neutral'], success=False)
    run(['--reference', 'neutral', '--roi', '0,0,2,2'], success=False)
    run(['--reference', 'gray'], success=False)
    reference_args = ['--reference', 'neutral', '--roi', '0,0,2,2',
                      '--matrix', 'bt709', '--range', 'full']
    small = run(reference_args)['neutral_reference']
    assert small['neutrality_verified'] is False
    assert small['sample_gate_passed'] is False and small['ratios'] is None
    run(reference_args + ['--reference', 'neutral'], success=False)
    assert original['whole']['y_mean'] == 81
    assert original['whole']['cb_mean'] == 90 and original['whole']['cr_mean'] == 240
    output = root / 'red.ppm'
    converted = run(['--matrix', 'bt601', '--range', 'limited', '--ppm', str(output)])
    expected = b'P6\n2 2\n255\n' + bytes([254, 0, 0] * 4)
    assert output.read_bytes() == expected
    assert abs(converted['whole']['rgb']['red_mean'] - 254.4399315) < .001
    candidate = root / 'candidate.nv12'
    candidate.write_bytes(bytes([83] * 4 + [88, 242]))
    difference = run(['--compare', str(candidate)])['comparison']
    assert difference['content_alignment_verified'] is False
    assert difference['y']['mean_error'] == 2 and difference['y']['mse'] == 4
    assert difference['cb']['mean_error'] == -2 and difference['cr']['mean_error'] == 2
    assert difference['y']['samples'] == 4 and difference['cb']['samples'] == 1
    identity = run(['--compare', str(source)])['comparison']
    assert identity['y']['identical'] and identity['y']['psnr_db'] is None
    run(['--compare', str(candidate), '--compare', str(source)], success=False)
    candidate.write_bytes(b'\x00' * 5)
    run(['--compare', str(candidate)], success=False)
    candidate.write_bytes(b'\x00' * 12)
    run(['--compare', str(candidate)], success=False)
    run(['--compare', str(root / 'missing.nv12')], success=False)
    run(['--matrix', 'bt601', '--range', 'limited', '--ppm', str(output)], success=False)
    assert output.read_bytes() == expected, 'existing artifact was overwritten'

    run(['--matrix', 'bt601'], success=False)
    run(['--range', 'full'], success=False)
    run(['--ppm', str(root / 'missing-color.ppm')], success=False)
    run(['--matrix', 'bt2020', '--range', 'full'], success=False)
    run(['--roi', '0,0,2,2,'], success=False)
    run(['--roi', '1,0,2,2'], success=False)
    run(['--width', '3'], success=False)
    run(['--uv-offset', '3'], success=False)
    run(['--y-stride', '99999999999999999999'], success=False)
    source.write_bytes(source.read_bytes()[:-1])
    run(success=False)
    source.write_bytes(bytes([81] * 4 + [90, 240]) * 2)
    run(success=False)

    source.write_bytes(bytes([81] * 4 + [90, 240]))
    layout = root / 'saved.layout'
    fourcc = int.from_bytes(b'NM12', 'little')
    fields = dict(width=2, height=2, y_stride=2, uv_stride=2, uv_offset=4,
                  file_bytes=6, fourcc=fourcc, planes=2, colorspace=8,
                  transfer=1, encoding=2, quantization=1)

    def write_layout(changes=None, suffix=''):
        current = fields | (changes or {})
        layout.write_text('RKROBOT_NV12_LAYOUT_V1\n' + ''.join(
            f'{key}={value}\n' for key, value in current.items()) + suffix)

    base = [args.binary, '--input', str(source), '--layout', str(layout)]
    write_layout()
    saved = run()
    assert saved['layout_source'] == 'saved'
    assert saved['layout_frame_binding_verified'] is False
    assert saved['v4l2_metadata']['encoding'] == 2
    assert saved['matrix'] is None and saved['whole']['rgb'] is None
    assert saved['whole'] == original['whole']
    assert run(['--compare', str(source)])['comparison']['cr']['identical']
    # Metadata is retained, not used to silently choose a conversion matrix.
    saved_color = run(['--matrix', 'bt601', '--range', 'limited'])
    assert saved_color['whole'] == converted['whole']
    for option in ('--width', '--height', '--y-stride', '--uv-stride', '--uv-offset'):
        run([option, '2'], success=False)
    run(['--layout', str(layout)], success=False)
    for changes in ({'width': 4}, {'uv_offset': 3}, {'file_bytes': 7},
                    {'fourcc': int.from_bytes(b'NV21', 'little')},
                    {'planes': 1}, {'height': 4294967296}):
        write_layout(changes)
        run(success=False)
    write_layout(suffix='width=2\n')
    run(success=False)
    for content in ('RKROBOT_NV12_LAYOUT_V2\n', 'x' * 129 + '\n', '',
                    'RKROBOT_NV12_LAYOUT_V1\nwidth=-2\n'):
        layout.write_text(content)
        run(success=False)
    write_layout()
    # Explicit neutral ROI on a sufficiently large bounded gray fixture.
    gray = root / 'gray.nv12'
    gray.write_bytes(bytes([128]) * (32 * 32 * 3 // 2))
    original_base = base
    base = [args.binary, '--input', str(gray), '--width', '32', '--height', '32']
    large = run(['--reference', 'neutral', '--roi', '0,0,32,32',
                 '--matrix', 'bt709', '--range', 'full'])['neutral_reference']
    assert large['sample_gate_passed'] and large['eligible_pixels'] == 1024
    assert large['ratios']['red_over_green'] == large['ratios']['blue_over_green'] == 1
    gray.write_bytes(bytes([255]) * 1024 + bytes([128]) * 512)
    clipped = run(['--reference', 'neutral', '--roi', '0,0,32,32',
                   '--matrix', 'bt709', '--range', 'full'])['neutral_reference']
    assert clipped['high_channel_pixels'] == 1024 and clipped['ratios'] is None
    base = original_base
    source.write_bytes(source.read_bytes() * 2)
    run(success=False)
    source.write_bytes(b'\x00' * 5)
    run(success=False)

print('NV12 saved/manual layouts, explicit color and exclusive-output contracts passed')
