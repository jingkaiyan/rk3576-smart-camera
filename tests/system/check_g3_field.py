"""Verify G3 board telemetry from the scene test and isolated pressure replay."""
from pathlib import Path
import json
import sys

root=Path(sys.argv[1])

def rows(file):
    for line in (root/file).read_text().splitlines():
        yield dict(item.split("=",1) for item in line.split() if "=" in item)

scene=list(rows('rates'))
for rate in [15,30,40,60]:
    samples=[r for r in scene if int(r['from'])==rate==int(r['target'])
             and int(r['rate'])==rate and r['video_ok']=='1' and
             abs(float(r['fps'])-rate)<2 and int(r['age95_ms'])<100]
    if not samples:
        raise ValueError(f'missing stable scene at {rate}')
    print(rate,len(samples),samples[0]['fps'])

replay=list(rows('fixture.log'))
for reason,lo,hi,cap in [('ddr',8,19,30),('storage',19,30,30),
                         ('buffer',30,41,20),('npu',41,55,30)]:
    segment=[r for r in replay if lo<=int(r['fixture_step'])<hi]
    bad=[r for r in segment if r['pressure']==reason and int(r['rate'])<=cap]
    if not bad or not any(r['pressure']=='normal' and r['rate']=='60' and
                          int(r['fixture_step'])>int(bad[-1]['fixture_step'])
                          for r in segment):
        raise ValueError(f'no recovery for {reason}')
    print(reason,'recovered')

for name in ['base','tuned','hi0','hi1','finalrun']:
    report=json.loads((root/(name+'.trace')/'report.json').read_text())
    kernel=report['kernel']
    if kernel['sequence_gaps'] or kernel['trace_overruns'] or not kernel['frames']:
        raise ValueError(name+' incomplete')
    if 'early_exit=0' not in (root/(name+'.sub')).read_text():
        raise ValueError(name+' receiver failed')
    print(name,kernel['capture_wakeup_to_run']['p99_ms'])
