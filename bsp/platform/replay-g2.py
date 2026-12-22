"""Replay one private board capture. Use validated kernel probe output only."""
import csv
import json
from pathlib import Path
import re
import subprocess
import sys


from collections import defaultdict
import tempfile


def sessions(path, binary):
    # Keep metrics for main and auxiliary sessions separate without a second
    # percentile implementation. Do not split a single capture without limits.
    groups = defaultdict(list)
    with (path/'frames.rkt').open() as f:
        next(f)
        for row in f:
            generation = int(row.split()[1])
            if generation:
                groups[generation].append(row)
    if len(groups) > 64:
        raise ValueError('too many sessions, inspect restart loop')
    result = {}
    with tempfile.TemporaryDirectory() as folder:
        for generation, rows in groups.items():
            frame_file = Path(folder)/'session.rkt'
            frame_file.write_text(f'RKTRACE1 {len(rows)} 0 0 0\n'+''.join(rows))
            stats = json.loads(subprocess.check_output([binary,'--replay',frame_file]))
            # Loss may cover other sessions on the same thread. Keep it global.
            for key in ('overwritten','sender_loss_lower_bound','invalid','trigger_event'):
                del stats[key]
            stats['owner_pids'] = sorted({int(row.split()[7]) for row in rows
                                          if row.split()[8]=='1'})
            result[str(generation)] = stats
    return result



def join(root, probe):
    kernel = root / 'kernel'
    meta = (kernel / 'capture.meta').read_text().splitlines()
    if (root / 'boot').read_text().strip() != meta[1]:
        raise ValueError('boot mismatch')
    minor, _, owner = map(int, re.match(r'minor=(\d+) tid=(\d+) tgid=(\d+)', meta[2]).groups())
    csv_file = root / 'frames.csv'
    stats = json.loads(subprocess.check_output([probe, kernel / 'video.trace',
                       kernel / 'stats.txt', str(minor), csv_file]))
    rows = {}
    with csv_file.open() as f:
        for row in csv.DictReader(f):
            rows.setdefault(int(row['sequence']), []).append(row)
    matches, misses = [], 0
    with (root / 'frames.rkt').open() as f:
        next(f)
        for line in f:
            ns, session, token, _, _, seq, slot, pid, stage = map(int, line.split())
            if stage != 1 or pid != owner:
                continue
            candidates = [r for r in rows.get(seq, [])
                          if 0 <= ns - int(r['ioctl_dq_ns']) <= 500_000_000
                          and (not r['return_ns'] or int(r['return_ns']) >= ns)]
            if len(candidates) != 1:
                misses += 1
                continue
            row = candidates[0]
            rows[seq].remove(row)
            matches.append([session, token, seq, slot, row['index'], ns-int(row['ioctl_dq_ns'])])
    with (root / 'joined.csv').open('w') as f:
        w = csv.writer(f)
        w.writerow(['generation','token','sequence','ipc_slot','v4l2_index','dq_owner_ns'])
        w.writerows(matches)
    values = sorted(row[-1] for row in matches)
    result = dict(n=len(values), unmatched_or_outside=misses)
    for p in (50,99):
        if values:
            result[f'p{p}_us'] = values[(len(values)*p-1)//100]/1000
    return dict(kernel=stats, dq_owner=result)


def main():
    path, binaries = map(Path,sys.argv[1:])
    app = json.loads(subprocess.check_output([binaries/'rkcam-trace','--replay',path/'frames.rkt']))
    report = dict(app=app, sessions=sessions(path,binaries/'rkcam-trace'))
    for tool in ('perf','bpf','kernel'):
        status = path / (tool+'.status')
        report[tool] = status.read_text().strip() if status.exists() else 'absent'
    if report['kernel']=='ok':
        report.update(join(path,binaries/'kernel_video_trace_probe'))
    print(json.dumps(report,indent=2))


if __name__ == '__main__':
    main()
