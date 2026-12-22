"""Fault injection touches only private synthetic files and an owned sleep child."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

p=argparse.ArgumentParser();p.add_argument('--binary',required=True);a=p.parse_args()
child=subprocess.Popen(['sleep','60'])
try:
    with tempfile.TemporaryDirectory(prefix='display-health-') as directory:
        path=Path(directory)/'ready.json'
        def write(n):
            temp=path.with_suffix('.next')
            temp.write_text(json.dumps(dict(frames=n,width=1280,height=720,format='ARGB8888')))
            os.replace(temp,path)
        def command(seconds):
            return [a.binary,'--pid',str(child.pid),'--seconds',str(seconds),'--metadata',str(path)]
        write(0)
        probe=subprocess.Popen(command(9),stdout=subprocess.PIPE,text=True)
        for n in range(1,4):
            time.sleep(.7);write(n)
        text=probe.communicate(timeout=12)[0]
        rows=[json.loads(line) for line in text.splitlines()]
        assert probe.returncode==1 and rows[-1]['state']=='MirrorStalled'
        assert any(r['state']=='MirrorProgressing' for r in rows)
        path.write_text('{invalid')
        unknown=subprocess.run(command(1),capture_output=True,text=True,timeout=5)
        assert unknown.returncode==1 and all(json.loads(x)['state']=='Unknown' for x in unknown.stdout.splitlines())
        path.unlink();os.mkfifo(path)
        fifo=subprocess.run(command(1),capture_output=True,text=True,timeout=5)
        assert fifo.returncode==1 and all(json.loads(x)['state']=='Unknown' for x in fifo.stdout.splitlines())
        path.unlink();write(10)
        live=subprocess.Popen(command(4),stdout=subprocess.PIPE,text=True)
        for n in range(11,16):
            time.sleep(.7);write(n)
        text=live.communicate(timeout=6)[0]
        assert live.returncode==0 and json.loads(text.splitlines()[-1])['state']=='MirrorProgressing'
finally:
    child.terminate();child.wait(timeout=3)
print('Probe synthetic progress/stall, malformed metadata and nonblocking FIFO rejection passed')
