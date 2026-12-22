"""Cross-check software milestones against observed V4L2 QBUF. No media access."""
from collections import defaultdict
import csv
import json
from pathlib import Path
import sys


def analyze(root):
    report = json.loads((root/'report.json').read_text())
    app, kernel = report['app'], report['kernel']
    if any(app[k] for k in ('invalid','overwritten','sender_loss_lower_bound','reverse','duplicates')):
        raise ValueError('incomplete or ambiguous app trace')
    if kernel['trace_overruns'] or kernel['sequence_gaps']:
        raise ValueError('kernel gap')
    with (root/'frames.csv').open() as f:
        frames = list(csv.DictReader(f))
    returns = {int(r['sequence']):int(r['return_ns']) for r in frames if r['return_ns']}
    if len(frames) != len({r['sequence'] for r in frames}):
        raise ValueError('ambiguous repeated sequence')
    keys = {}
    with (root/'joined.csv').open() as f:
        for row in csv.DictReader(f):
            key = tuple(int(row[x]) for x in ('generation','token','sequence','ipc_slot'))
            if key[2] in returns:
                keys[key] = returns[key[2]]
    intervals = defaultdict(list)
    rx, ack = set(), set()
    names = {5:'encoded_output',9:'rga_done',11:'infer_done',13:'display_ref_end',14:'before_ack_send'}
    with (root/'frames.rkt').open() as f:
        next(f)
        for line in f:
            ns,gen,token,_,_,seq,slot,pid,event = map(int,line.split())
            key = gen,token,seq,slot
            if key not in keys:
                continue
            if event == 2:
                rx.add((key,pid))
            if event == 14:
                ack.add((key,pid))
            if event in names:
                intervals[names[event]].append(keys[key]-ns)
    result = dict(complete_frames=len(keys),receives=len(rx),missing_ack=len(rx-ack))
    for name, values in intervals.items():
        result[name] = dict(n=len(values),after_qbuf=sum(t < 0 for t in values),
                            min_lead_us=min(values)/1000)
    print(root.name,json.dumps(result))
    # Neither postprocessing on an independent RGB tensor nor emission of a
    # compressed AU requires the original NV12 surface to remain outstanding.
    return (bool(keys) and bool(rx) and rx == ack and
            all(min(intervals.get(n,[0]))>=0 for n in
                ('before_ack_send','rga_done','display_ref_end')))


if __name__ == '__main__':
    if len(sys.argv)<2:
        raise SystemExit('usage: check-g2-retirement.py CAPTURE_DIR ... after replay-g2.py')
    raise SystemExit(0 if all([analyze(Path(x)) for x in sys.argv[1:]]) else 1)
