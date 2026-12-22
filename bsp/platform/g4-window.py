"""Summarize the G4 LAN test using board timestamps, keeping route changes visible."""
from datetime import datetime, timezone, timedelta
import argparse
import math
import re
import statistics
import runpy
from pathlib import Path

correlate = runpy.run_path(str(Path(__file__).with_name('g4-correlate.py')))['correlate']


def summarize(prefix):
    def read(ext):
        return Path(prefix + '.' + ext).read_text().splitlines()

    skew, error = map(float, read('skew')[0].split())
    cuts = [int(v)*1000 for v in read('times') if v.isdigit()]
    if len(cuts) != 4 or cuts != sorted(set(cuts)):
        raise ValueError('expected four ordered isolation edges')
    a, b, c, d = cuts
    log = read('app')
    rows = list(correlate(read('board'), log, skew))
    if not rows:
        raise ValueError('no matched video samples')
    audio, fps, changes = [], [], []
    # Android logcat uses the handset's local time (UTC+8 here).
    zone = timezone(timedelta(hours=8))
    anchor = datetime.fromtimestamp(a/1000, zone)
    for line in log:
        if not re.match(r'^\d\d-\d\d ', line):
            continue
        date = datetime.strptime(f'{anchor.year}-'+line[:18], '%Y-%m-%d %H:%M:%S.%f')
        t = date.replace(tzinfo=zone).timestamp()*1000 - skew
        if abs(t-a)>86400000:
            raise ValueError('logcat date outside trial')
        for pattern, values in [(r'avUs=(-?\d+)', audio), (r'fps=(\d+)', fps)]:
            match = re.search(pattern, line)
            if match and int(match[1]) != -(1 << 63):
                values.append((t, abs(int(match[1]))))
        if 'route=' in line or 'offline=' in line or 'policy only' in line:
            changes.append((round((t-a)/1000, 1), line.split(' : ')[-1]))

    print('clock offset, uncertainty (ms)', skew, error)
    print('route events (s from short outage)', changes)
    print('phase, samples, median_ms, p95_ms, max_sample_gap_ms, mean_fps, av_abs_p95_ms, av_abs_max_ms')
    def p95(v):
        return round(sorted(v)[math.ceil(.95*len(v))-1], 2)

    for label, lo, hi in [('initial', 0, a), ('short', a, b), ('recovery1', b, c),
                          ('long', c, d), ('recovery2', d, math.inf), ('all', 0, math.inf)]:
        times = [t for t, _ in rows if lo <= t < hi]
        delays = [x for t, x in rows if lo <= t < hi]
        av = [x/1000 for t, x in audio if lo <= t < hi]
        rates = [x for t, x in fps if lo <= t < hi]
        if not delays or not rates or not av:
            print(label, 'incomplete')
            continue
        gap = max((y-x for x, y in zip(times, times[1:])), default=0)
        print(label, len(delays), round(statistics.median(delays), 2), p95(delays),
              round(gap, 2), round(statistics.mean(rates), 2), p95(av), round(max(av), 2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('prefix', help='path prefix of .board .app .skew .times')
    summarize(parser.parse_args().prefix)
