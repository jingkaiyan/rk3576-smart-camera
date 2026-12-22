"""CLI JSON, true plane strides, ROI parsing and rejected input contracts."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True)
args = parser.parse_args()
with tempfile.TemporaryDirectory(prefix='rk3576-metering-') as temporary:
    root = Path(temporary)
    frame, layout = root / 'frame.nv12', root / 'frame.layout'
    fields = dict(width=32, height=32, y_stride=40, uv_stride=40, uv_offset=1280,
                  file_bytes=1920, fourcc=int.from_bytes(b'NM12', 'little'), planes=2,
                  colorspace=8, transfer=1, encoding=2, quantization=1)
    layout.write_text('RKROBOT_NV12_LAYOUT_V1\n' + ''.join(f'{k}={v}\n' for k, v in fields.items()))
    data = bytearray([255] * 1920)
    for row in range(32):
        data[row * 40:row * 40 + 32] = bytes([90] * 32)
    frame.write_bytes(data)
    base = [args.binary, '--input', str(frame), '--layout', str(layout)]

    def run(extra=(), success=True):
        result = subprocess.run(base + list(extra), text=True, capture_output=True, timeout=5)
        assert (result.returncode == 0) == success, result.stdout + result.stderr
        if not success:
            assert not result.stdout, result.stdout
            return
        return json.loads(result.stdout)

    value = run()
    assert value['summary']['pixels'] == 1024 and value['summary']['mean'] == 90
    assert sum(value['histogram']) == 1024 and value['histogram'][90] == 1024
    assert value['summary']['median'] == 90 and not value['explicit_roi']
    assert len(value['grid']['tiles']) == 225
    assert sum(t['summary']['pixels'] for t in value['grid']['tiles']) == 1024
    roi = run(['--roi', '2,2,30,30'])
    assert roi['explicit_roi'] and roi['summary']['pixels'] == 900
    for extra in [('--roi', '2,2,30,30,'), ('--roi', '1,0,30,30'), ('--roi', '0,0,2,2'),
                  ('--roi', '999999999999999999999,0,30,30'), ('--roi', '0,0,34,32'),
                  ('--roi', '0,0,30,30', '--roi', '0,0,32,32'), ('--unknown', '1'),
                  ('--input', str(frame)), ('--roi',)]:
        run(extra, success=False)
    frame.write_bytes(data[:-1])
    run(success=False)
    frame.write_bytes(data + b'\0')
    run(success=False)
    frame.write_bytes(data)
    layout.write_text('bad layout\n')
    run(success=False)
print('Metering CLI stride, JSON, ROI and malformed input contracts passed')
