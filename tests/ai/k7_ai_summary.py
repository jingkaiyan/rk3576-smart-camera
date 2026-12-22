"""Summarize K7 board-local FPS and age samples. No media input."""
from pathlib import Path
import statistics as st
import re, json, sys
p=Path(sys.argv[1])
for name in ['unlimited','adapt','g5']:
    data=(p/(name+'.log')).read_text()
    rows=[(float(t),json.loads(x)) for t,x in re.findall(
        r'^\[\s*([0-9.]+)\].*?({"event":"stream_status".*})$',data,re.M)]
    (a,u),(b,v)=rows[0],rows[-1]
    print(name,'sec',round(b-a,3),'raw/input/output fps',
          *[round((v[k]-u[k])/(b-a),3) for k in
            ['raw_frames','encoder_input_frames','encoder_output_frames']],
          'CIF counters',re.findall(r'csi over flow:(\d+)',data))
samples=[json.loads('{'+s.strip().rstrip(',')+'}') for s in (p/'metrics.csv').read_text().splitlines()]
a,b=samples[0],samples[-1]
dt=(int(b['time'])-int(a['time']))/1e9
print(len(samples),'samples',dt,'s',round((b['frame']-a['frame'])/dt,3),'fps',
      'gaps',b['ipcGaps']-a['ipcGaps'],'expired',b['expired']-a['expired'])
for key in ('preprocess','inference','age'):
    v=[x[key] for x in samples]
    print(key,'ms p50/p95', round(st.median(v),3),round(st.quantiles(v,n=100)[94],3))
