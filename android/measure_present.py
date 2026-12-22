"""Collect only K7 counters and SurfaceFlinger actual present times, never frames."""
import subprocess as sp, time, re, sys, json, shlex
adb, seconds=sys.argv[1:3]
probe=len(sys.argv)>3 and sys.argv[3]=="probe"
pkg="com.jky.hevcprobe" if probe else "com.jky.camera"
def shell(s):
    return sp.check_output([adb,'shell',s],text=True,timeout=5)
pid=shell('pidof '+pkg).strip()
assert pid.isdigit()
end=time.monotonic()+float(seconds)
seen=0
while time.monotonic()<end:
    tick=time.monotonic()
    layers=re.findall(r'([\da-fA-F]+ SurfaceView\['+re.escape(pkg)+r'/[^\]]+\]\(BLAST\)#\d+)',shell('dumpsys SurfaceFlinger --list'))
    record={'time':time.time(),'present':[]}
    if len(layers)==1:
        data=shell('dumpsys SurfaceFlinger --latency '+shlex.quote(layers[0]))
        ts=sorted({int(f[1]) for line in data.splitlines() if len(f:=line.split())==3 and f[1].isdigit() and seen<int(f[1])<2**63-1})
        if ts:
            if seen: record['present']=ts
            seen=ts[-1]
    record['stats']=shell('logcat --pid='+pid+' -d -s '+('K7HEVC' if probe else 'K7Sync')+':D |tail -3').splitlines()
    track=shell("dumpsys media.audio_flinger |awk '/Output devices:/ {d=$0} !found && /yes +"+pid+"/ {print d;print;found=1}'")
    route=re.search(r'AUDIO_DEVICE_OUT_([A-Z0-9_]+)',track)
    if route: record['route']=route[1]
    latency=re.search(r'\s(\d+\.\d+) [tk]\s',track)
    if latency: record['track_ms']=float(latency[1])
    print(json.dumps(record),flush=True)
    time.sleep(max(.05,1-(time.monotonic()-tick)))
