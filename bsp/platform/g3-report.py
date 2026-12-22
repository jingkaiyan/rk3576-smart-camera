"""Summarize telemetry from g3-sample.sh. No image, detection or audio payloads."""
import json
from pathlib import Path
import re
import statistics
import sys


def pm(file):
    result={}
    for line in file.read_text().splitlines():
        path, state, active, suspended = line.split()
        result[Path(path).name]=(int(active),int(suspended))
    return result


def irq(file):
    return {int(parts[0][:-1]):list(map(int,parts[1:9]))
            for parts in (line.split() for line in file.read_text().splitlines())}


def summary(path):
    rows=[]
    for line in (path/'windows').read_text().splitlines():
        fields=line.split()
        row=dict(zip(('stamp','raw','submit','output'),map(int,fields[1:5])))
        row.update({k:float(v) for k,v in re.findall(r'\b(\w+):([\d.]+)',line)})
        ddr=re.search(r'ddr=(\d+)@(\d+)Hz',line)
        row['ddr']=int(ddr[1])
        row['ddr_hz']=int(ddr[2])
        cores=re.findall(r'Core\d+:\s*(\d+)%',line)
        if len(cores)!=2:
            raise ValueError('NPU load missing')
        row['npu0'],row['npu1']=map(int,cores)
        rows.append(row)
    for a,b in zip(rows,rows[1:]):
        if any(b[k]<a[k] for k in ('stamp','raw','submit','output','frame','time')):
            raise ValueError('restart or counter reset, split the sample')
    first,last=rows[0],rows[-1]
    def fps(k,clock):
        return round(1e9*(last[k]-first[k])/(last[clock]-first[clock]),3)
    out={'samples':len(rows),'video_fps':fps('output','stamp'),'ai_fps':fps('frame','time'),
         'encoder_max_pending':max(x['submit']-x['output'] for x in rows),
         'expired':last['expired']-first['expired'],'gaps':last['ipcGaps']-first['ipcGaps']}
    for key in ('ddr','ddr_hz','npu0','npu1','age','rate'):
        values=[r[key] for r in rows]
        out[key]=[min(values),statistics.median(values),max(values)]
    a,b=pm(path/'before.pm'),pm(path/'after.pm')
    out['active_pct']={}
    for device in a:
        on,off=[x-y for x,y in zip(b[device],a[device])]
        if min(on,off)<0:
            raise ValueError('PM counter reset')
        out['active_pct'][device]=round(100*on/(on+off),2) if on+off else None
    a,b=irq(path/'before.irq'),irq(path/'after.irq')
    out['irq_by_cpu']=[sum(b[k][i]-a[k][i] for k in a) for i in range(8)]
    return out


def transitions(log):
    start=None
    result=[]
    for line in log.read_text().splitlines():
        s=dict(pair.split('=',1) for pair in line.split())
        at=int(s['at_ns'])
        if int(s['rate'])<int(s['from']) and start is None:
            start=at
        if start and s['rate']=='60' and float(s['fps'])>=58 and s['from']=='60':
            result.append(round((at-start)/1e9,3))
            start=None
    return {'first_drop_to_58fps_s':result,'pending':start is not None}


for arg in sys.argv[1:]:
    p=Path(arg)
    print(p.name,json.dumps(summary(p) if p.is_dir() else transitions(p)))
