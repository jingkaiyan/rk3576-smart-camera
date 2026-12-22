"""Snapshot semantics: observed route, missing evidence and artifact/process identity."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

binary = str(Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)

    def put(name, value):
        target = root / name.lstrip('/')
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(value)
        return target

    def sample():
        return json.loads(subprocess.check_output([binary, '--root', str(root)]))

    empty = sample()
    # Real sysfs reports a size unlike its content; exercise QFile's EOF semantics.
    live = json.loads(subprocess.check_output([binary]))
    online = Path('/sys/devices/system/cpu/online')
    if online.exists():
        assert live['cpu_online'] == online.read_text().strip()
    assert empty['kernel_release'] is None
    assert empty['isp']['actual_route'] == 'unknown'
    assert empty['isp']['request_matches_observation'] is None
    assert all(item['status'] == 'unreadable' for item in empty['artifacts'])

    put('/sys/module/video_rkisp/parameters/rdbk_auto', 'Y\n')
    put('/proc/rkisp-vir2', 'Isp online mode:frame0 (state:working)\n')
    assert sample()['isp']['request_matches_observation'] is False
    put('/proc/rkisp-vir2', 'Isp online frame:37 state:working\n')
    assert sample()['isp']['actual_route'] == 'online'
    assert sample()['isp']['request_matches_observation'] is False
    put('/proc/rkisp-vir2', 'Isp offline mode:frame1 (state:working)\n')
    assert sample()['isp']['request_matches_observation'] is True
    put('/proc/rkisp-vir2', 'unrecognized driver format')
    assert sample()['isp']['actual_route'] == 'unknown'
    assert sample()['isp']['request_matches_observation'] is None

    app = put('/opt/rk3576/bin/video_ui', 'first binary\n')
    first = sample()['artifacts'][0]['sha256']
    assert first == hashlib.sha256(app.read_bytes()).hexdigest()
    app.write_text('second binary\n')
    assert sample()['artifacts'][0]['sha256'] != first

    put('/proc/42/comm', 'video_ui\n')
    fields = ['S'] + ['0'] * 18 + ['998'] + ['0'] * 4
    put('/proc/42/stat', '42 (name with spaces) ' + ' '.join(fields))
    (root / 'proc/42/exe').symlink_to(app)
    process = sample()['processes'][0]
    assert process['start_ticks'] == '998'
    assert process['identity_stable'] is True
    assert process['executable']['sha256'] == sample()['artifacts'][0]['sha256']
    (root / 'proc/42/stat').unlink()
    assert sample()['processes'][0]['identity_stable'] is False

    put('/sys/devices/system/cpu/cpufreq/policy4/affected_cpus', '4 5 6 7\n')
    policy = sample()['cpufreq'][0]
    assert policy['affected_cpus'] == '4 5 6 7'
    assert policy['scaling_governor'] is None
print('PASS: route mismatch/unknown, hashes, process start identity and missing policy fields')
