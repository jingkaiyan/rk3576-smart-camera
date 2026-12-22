"""Join isolated direct SRT send windows with Android release callbacks by 33-bit video PTS."""
import re,sys,math,statistics
from collections import defaultdict

def fields(line):
    return {k:int(v) for k,v in re.findall(r'(\w+)=(-?\d+)',line)}

def correlate(board,phone,skew):
    sender=defaultdict(list)
    for line in board:
        if 'g4_video pts90=' in line:
            r=fields(line)
            sender[r['pts90']].append(r['wall_us']/1000)
    for line in phone:
        if 'releaseNs=' not in line:continue
        r=fields(line)
        shown=r['wall']-skew+(r['releaseNs']-r['monoNs'])/1e6
        candidates=[shown-t for t in sender[r['pts90']] if -50<=shown-t<5000]
        if len(candidates)==1: yield shown,candidates[0]

if __name__=='__main__':
    rows=list(correlate(open(sys.argv[1]),open(sys.argv[2]),float(sys.argv[3])))
    if len(sys.argv)>4 and rows:
        rows=[r for r in rows if r[0]>=rows[-1][0]-1000*float(sys.argv[4])]
    values=sorted(d for _,d in rows)
    if not values:sys.exit("no matching PTS")
    print("n",len(values),"duration_s",round((rows[-1][0]-rows[0][0])/1000,2),
          "median_ms",round(statistics.median(values),2),"p95_ms",round(values[math.ceil(len(values)*.95)-1],2))
