"""Validate a single k7-ddr-window.sh log, no inference from wall clock alone."""
import json
import re
import sys
from pathlib import Path

data = Path(sys.argv[1]).read_text()
target = int(sys.argv[2]) if len(sys.argv)>2 else 30
if target not in (20,30):
    raise ValueError("expected 20 or 30 fps")
def pair(pattern, kind=int):
    matches = re.findall(pattern, data, re.M)
    if len(matches) != 2:
        raise ValueError("missing or ambiguous measurement " + pattern)
    return [kind(x) for x in matches]

def delta(pattern):
    a, b = pair(pattern)
    return b-a

a, b = pair(r'^\[\s*([\d.]+)\].*stream_status', float)
c, d = pair(r'^\[\s*([\d.]+)\].*profile=720', float)
u, v = pair(r'^([\d.]+) [\d.]+$', float)
raw, enc, out = [delta('"'+key+'":(\\d+)') for key in
                 ('raw_frames','encoder_input_frames','encoder_output_frames')]
pending = [x-y for x,y in zip(pair(r'"encoder_input_frames":(\d+)'),
                              pair(r'"encoder_output_frames":(\d+)'))]
rates = dict(main=out/(b-a), aux=delta(r'profile=720 au=(\d+)')/(d-c),
             ai=delta(r'"frame":(\d+)')/(v-u))
errors = {key:delta(pattern) for key,pattern in
          [('cif',r'csi over flow:(\d+)'),('ipc',r'"ipcGaps":(\d+)'),
           ('isp',r'ErrCnt:(\d+)')]}
if "boot=" in data:
    for pattern in (r"^boot=([a-f0-9-]+)$", r"^roles=([0-9, ]+)$"):
        if len(set(pair(pattern,str))) != 1:
            raise ValueError("boot or role changed")
    if not data.endswith("window_complete\n"):
        raise ValueError("sample incomplete")
    for key in ("csi size err","csi bandwidth lack"):
        errors[key] = delta(key+r":(\d+)")
    route = "Isp online" if "Isp online" in data else "Isp offline mode"
    if route == "Isp online":
        pair("Isp online frame:(\\d+)")
    paths = ["rkisp_mainpath","rkisp_selfpath"]
    if route == "Isp offline mode":
        paths.append(route)
    for key in paths:
        errors[key] = delta(key+r".*?frameloss:(\d+)")
    if pair(r'"bitrate":(\d+)') != [24000000]*2:
        raise ValueError("wrong bitrate")
    errors["dropped"] = delta(r'"dropped":(\d+)')
if 'kernel_size=' in data:
    for key in ('kernel_size','kernel_drop','kernel_fifo'):
        errors[key] = int(re.search(key+r'=(\d+)',data)[1])
print(json.dumps(dict(seconds=b-a, fps=rates, raw=raw, submitted=enc,
                      encoded=out, pending=pending, errors=errors), indent=2))
ok = (pair(r'"rate":(\d+)') == [target,target] and min(b-a,d-c,v-u)>=119 and not any(errors.values()) and
      abs(raw-enc)<=1 and all(0<=n<=6 for n in pending) and
      59.8<=rates['main']<=60.3 and target-1<=rates['aux']<=target+1 and
      target-1<=rates['ai']<=target+1 and data.count('"ready":true')==2 and
      data.count('"directDma":true')==2 and
      data.count('rkisp_mainpath Format:NV12 Size:3840x2160')==2 and
      data.count('rkisp_selfpath Format:NV12 Size:1280x720')==2 and
      len(re.findall(r'(?:YUVME|BAY3D) +ON.*bypass:0',data))==4)
sys.exit(0 if ok else 1)
