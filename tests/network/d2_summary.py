"""Summarize RTCStats within an SSRC. Receiver age excludes the upstream path."""
import json
import sys
from statistics import median


def summarize(path):
    prev = None
    group = None
    for line in open(path):
        row = json.loads(line)
        value = row['stats']
        key = row['mbps'], row['requested'], value.get('ssrc')
        if not value:
            continue
        if group != key:
            if group:
                report(group, first, prev, ages)
            group, first, ages = key, row, []
        ages.extend(age for age in row['render']['ages'] if age >= 0)
        prev = row
    if group:
        report(group, first, prev, ages)


def report(group, first, last, ages):
    elapsed = last['t'] - first['t']
    if elapsed <= 0:
        return

    def delta(field):
        return last['stats'].get(field, 0) - first['stats'].get(field, 0)

    decoded = delta('framesDecoded')
    dropped = delta('framesDropped')
    ages.sort()
    print(round(first['t'], 1), round(last['t'], 1), *group[:2],
          round(delta('bytesReceived') * 8e-6 / elapsed, 2), round(decoded / elapsed, 2),
          delta('freezeCount'), dropped, round(100 * dropped / max(1, decoded + dropped), 2),
          round(median(ages)) if ages else '-', round(ages[int(.95 * len(ages))]) if ages else '-',
          last['render'].get('release'))


if __name__ == '__main__':
    for filename in sys.argv[1:]:
        print(filename, 'start end limit height mbps fps freezes drops drop% recv_ms_p50 p95 release')
        summarize(filename)
