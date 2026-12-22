"""Summarize per-session estimates. This cannot measure acoustic lip sync."""
import json, re, statistics, math, sys, collections

def percentile(values, p):
    return sorted(values)[math.ceil(len(values)*p)-1]

def summary(rows):
    pts=sorted(set(t for r in rows for t in r['present']))
    wall=rows[-1]['time']-rows[0]['time']
    print('wall=%.2fs'%wall,'samples',len(rows),'routes',collections.Counter(r.get('route','?') for r in rows))
    if len(pts)>1:
        dt=[(b-a)/1e6 for a,b in zip(pts,pts[1:])]
        print('Surface',len(pts),'fps %.2f'%(1e3/statistics.mean(dt)), 'P95 interval %.1f ms'%percentile(dt,.95),'max %.1f ms'%max(dt))
    stats={}
    for row in rows:
        for line in row['stats']:
            if 'K7Sync' in line and 'rx=' in line:
                stats[line]=row['time']
    print('samples by path',collections.Counter(line.split(' : ')[-1].split(' rx=')[0] for line in stats))
    for field in ['rx','dec','draw','aj','vj','est','track_ms']:
        pairs=[]
        for line,t in stats.items():
            m=re.search(r'\b'+field+r'=(-?[0-9.]+)',line)
            if m: pairs.append((t,float(m[1])))
        if field=='track_ms': pairs=[(r['time'],r[field]) for r in rows if field in r]
        if not pairs: continue
        values=[v for t,v in pairs]
        head=[v for t,v in pairs if t<pairs[0][0]+60]
        tail=[v for t,v in pairs if t>pairs[-1][0]-60]
        print(field,len(values),'p50 %.2f absP95 %.2f first60 %.2f last60 %.2f'%(statistics.median(values),percentile(list(map(abs,values)),.95),statistics.median(head),statistics.median(tail)))
if __name__=='__main__':
    rows=[json.loads(line) for line in open(sys.argv[1]) if line.endswith('\n')]
    summary(rows)
