"""Linux collector lifecycle checks; no media capture or privileged controls."""
import argparse
import json
import os
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True)
args = parser.parse_args()


def probe(pid):
    result = subprocess.run([args.binary, '--pid', str(pid), '--duration-seconds', '3',
                             '--warmup-seconds', '0'], capture_output=True, text=True, timeout=10)
    rows = [json.loads(line) for line in result.stdout.splitlines()]
    assert rows[0]['type'] == 'header' and rows[-1]['type'] == 'summary'
    return result.returncode, rows


code, rows = probe(os.getpid())
assert code == 0 and rows[-1]['valid']
assert rows[-1]['processes'][0]['warm_rss_slope_bytes_per_second'] is None
assert rows[-1]['samples'] >= 3
assert rows[1]['processes'][0]['cpu_one_core_percent'] is None
assert all(isinstance(row['devfreq_hz'], list) for row in rows if row['type'] == 'sample')
# Optional Rockchip-only sensor: absence is unknown, never a fabricated zero.
for row in rows:
    if row['type'] != 'sample':
        continue
    load = row['dmc_load']
    assert load is None or (set(load) == {'busy_channel_percent', 'frequency_hz'}
                            and load['busy_channel_percent'] >= 0 and load['frequency_hz'] > 0)

sleeper = subprocess.Popen(['sleep', '1'])
try:
    code, rows = probe(sleeper.pid)
    assert code != 0 and not rows[-1]['valid']
    assert not rows[-1]['processes'][0]['identity_intact']
finally:
    sleeper.wait(timeout=5)
invalid = subprocess.run([args.binary, '--pid', '-1'], capture_output=True, timeout=5)
assert invalid.returncode != 0
print('Collector JSON, short-window unknown, process exit and invalid CLI passed')
