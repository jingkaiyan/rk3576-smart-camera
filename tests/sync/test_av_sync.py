"""Exercise decoded flash/tone timing, including an intentionally wrong oracle."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True)
args = parser.parse_args()
with tempfile.TemporaryDirectory(prefix='rk3576-av-sync-') as directory:
    for offset, expected, passed in ((0, 0, True), (120, 120, True),
                                     (-120, -120, True), (120, 0, False)):
        result = subprocess.run(
            [args.binary, '--offset-ms', str(offset), '--expect-ms', str(expected),
             '--output', str(Path(directory) / f'{offset}-{expected}.ts')],
            capture_output=True, text=True, timeout=30)
        if not result.stdout.strip():
            raise AssertionError(result.stderr[-2000:])
        report = json.loads(result.stdout.splitlines()[-1])
        assert (result.returncode == 0) == passed, (report, result.stderr[-2000:])
        assert report['passed'] == passed, report
        assert len(report['video_markers_ms']) == len(report['audio_markers_ms']) == 3, report
        assert report['invalid_timestamps'] == report['timestamp_regressions'] == 0, report
        if passed:
            assert report['maximum_error_ms'] <= 40, report
        else:
            assert min(report['audio_minus_video_ms']) > 80, report
        print(json.dumps(report), flush=True)
