"""Report observed DMA calls, MPP mappings and interval-level SRT statistics."""
from collections import Counter
from pathlib import Path
import csv
import json
import re
import sys


def pools(path):
    out = {}
    ranges = []
    for line in path.read_text().splitlines():
        if line == 'session iova range dump:':
            ranges = []
        match = re.search(r'\(\s*(\d+) KiB\)', line)
        if match:
            ranges.append(int(match[1]))
        match = re.match(r'session: pid=(\d+) index=(\d+)', line)
        if match:
            key = '/'.join(match.groups())
            out[key] = dict(mappings=len(ranges), mapped_kib=sum(ranges))
            ranges = []
    return out


def report(root):
    kernel = root/'kernel'
    trace = (kernel/'video.trace').read_text()
    functions = Counter(re.findall(r': (dma_buf_\w+) <-', trace))
    fences = Counter(re.findall(r': (dma_fence_\w+): driver=(\S+)', trace))
    raw = json.loads((root/'report.json').read_text())
    if raw['kernel']['trace_overruns'] or raw['kernel']['sequence_gaps']:
        raise ValueError('loss in kernel trace')
    with (root/'frames.csv').open() as f:
        frames = [(int(row['ioctl_dq_ns']),int(row['sequence'])) for row in csv.DictReader(f)]
    intervals = []
    last = None
    for line in (root/'net.log').read_text().splitlines():
        row = dict(kv.split('=',1) for kv in line.split()[1:])
        if row['valid']!='1' or row['height']!='720':
            last = None
            continue
        t, sent, count = (int(row[k]) for k in ('ns','bytes','retrans'))
        if last and 0 < t-last[0] < 2_000_000_000 and sent>=last[1] and count>=last[2]:
            seq = [s for ns,s in frames if last[0]<ns<=t]
            if seq and last[0]>=frames[0][0] and t<=frames[-1][0]:
                intervals.append(dict(first=seq[0],last=seq[-1],sent=sent-last[1],
                                      retrans=count-last[2],queue_ns=int(row['queue_ns'])))
        last=t,sent,count
    return dict(dma=functions, fences={'/'.join(k):v for k,v in fences.items()},
                mpp={name:pools(kernel/('mpp.'+name)) for name in ('before','after')},
                srt_intervals=intervals)


if __name__=='__main__':
    print(json.dumps(report(Path(sys.argv[1])),indent=2))
