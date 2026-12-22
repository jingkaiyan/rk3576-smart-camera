"""Run inside evidence directory, count HTTP body bytes, not TLS or headers."""
from pathlib import Path
from collections import defaultdict
import re,json
requests=defaultdict(list)
for line in Path("meter.log").read_text().splitlines():
    label,code,a,b,n,t=line.split()
    requests[label].append((int(code),int(a),int(b),int(n),float(t)))
# A separate 'info' call precedes the clean run. Start at the last initial 0-3 probe.
rows=requests["adapt"]
start=max(i for i,r in enumerate(rows) if r[1:3]==(0,3))
requests["adapt"]=rows[start:]
def verify(cond):
    if not cond: raise ValueError("evidence mismatch")
baseline=int(re.search(r"bytes=(\d+)",Path("baseline.log").read_text())[1])
verify(baseline==sum(x[3] for x in requests["baseline"])==179807584)
out={"baseline":{"bytes":baseline,"download_s":float(Path("baseline.log").read_text().split("seconds=")[1])}}
expected=set(re.findall(r"^[a-f0-9]{64} ",Path("plain.log").read_text(),re.M))
verify({x.strip() for x in expected}==set(re.findall(r"Checksum:  ([0-9a-f]{64})",Path("sign.log").read_text())) and len(expected)==3)
for name in ["local","plain","adapt","retry","warm"]:
    text=Path(name+".log").read_text()
    verify(text.endswith("FINISHED\n") and "Installation " in text and "100% Installing done" in text)
    verify(set(re.findall(r"^[a-f0-9]{64} ",text,re.M))==expected)
    verify("Continuing after adaptive mode error" not in text)
    t0,t1,t2=map(int,re.findall(r"^\d{10}$",text,re.M))
    lines=requests[name]
    data=sum(x[3] for x in lines)
    failures=[r for r in lines if r[0]!=206]
    if name=="retry":
        verify(len(failures)==1 and failures[0][0]==503 and "retrying 1/5" in text)
        verify(any(r[0]==206 and r[1:3]==failures[0][1:3] for r in lines))
    else:verify(not failures)
    if name!="local":
        verify(len(lines)-len(failures)==int(re.search(r"nbd total: count=(\d+)",text)[1]))
    sources=list(map(int,re.findall(r"source_image: count=(\d+)",text)))
    if name in ("retry","adapt","warm"):verify(len(sources)==3)
    out[name]=dict(body_bytes=data,requests=len(lines),errors=len(failures),
        install_s=t1-t0,readback_s=t2-t1,source_blocks=sources)
    cursor=unique=0
    for code,a,b,n,_ in sorted(lines,key=lambda row: row[1]):
        if code!=206:continue
        verify(b-a+1==n)
        unique+=max(0,b+1-max(cursor,a))
        cursor=max(cursor,b+1)
    out[name]["overlap_bytes"]=data-unique
    if data:out[name]["saving_pct"]=round(100*(1-data/baseline),2)
print(json.dumps(out,indent=2))
