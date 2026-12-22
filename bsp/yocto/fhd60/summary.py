#!/usr/bin/env python3
"""Summarise statistics only. Do not read detections, media or audio."""
import json,statistics as st,sys
from pathlib import Path
lines=Path(sys.argv[1]).read_text().splitlines()
assert len(lines)%2==0 and len(lines)>2
enc=[list(map(int,s.split())) for s in lines[::2]]
samples=[json.loads('{'+s.rstrip(',')+'}') for s in lines[1::2]]
for x,y in zip(enc,enc[1:]):
    assert len(x)==len(y)==4 and all(a<=b for a,b in zip(x,y)) and x[0]<y[0]
t=(enc[-1][0]-enc[0][0])/1e9
print('source, input, output',round(t,3),'s',*[round((b-a)/t,3) for a,b in zip(enc[0][1:],enc[-1][1:])])
a,b=samples[0],samples[-1]
dt=(int(b['time'])-int(a['time']))/1e9
print('AI',round(dt,3),'s',b['frame']-a['frame'],round((b['frame']-a['frame'])/dt,3),'fps',
      'gaps',b['ipcGaps']-a['ipcGaps'],'expired',b['expired']-a['expired'])
for key in ('preprocess','inference','age'):
    v=[x[key] for x in samples]
    print(key,'ms p50/p95',round(st.median(v),3),round(st.quantiles(v,n=100)[94],3))
for key in ('rate','directDma','ready'):
    print(key,set(x[key] for x in samples))

