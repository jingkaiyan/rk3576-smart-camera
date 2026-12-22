"""Sample a persistent synthetic owner between repeated independent viewer sessions."""
from pathlib import Path
import tempfile
import subprocess
import json
import time
import os
import sys

build = Path(sys.argv[1]).resolve()
cycles = int(sys.argv[2]) if len(sys.argv)>2 else 30
if cycles<3:
    raise ValueError("at least 3 sessions required")
with tempfile.TemporaryDirectory() as d:
    sock = d+'/frames'
    env = {k:v for k,v in os.environ.items() if k not in (
        'K7_CAPTURE_ROLE','RKROBOT_DMA_READY_FD','RKROBOT_UPLINK_SIZE','K7_LEASE_STATS')}
    env['RKROBOT_IPC_BUFFERS']='8'
    with subprocess.Popen([build/'g1_mock_owner',sock,'90'],env=env,
                          stdout=subprocess.PIPE,text=True) as proc:
        try:
            while True:
                line=proc.stdout.readline()
                if not line: raise RuntimeError("owner quit before startup")
                if 'service ready generation=' in line: break
            rows=[]
            for i in range(cycles):
                subprocess.run([build/'dma_lease_fault_probe',sock,'healthy'],
                               check=True,timeout=5,stdout=subprocess.DEVNULL)
                time.sleep(.08)
                for attempt in range(5):
                    sample=json.loads(subprocess.check_output(
                        [build/"rkcam-memstat","--pid",str(proc.pid)],timeout=3))
                    row=sample["processes"][0]
                    if not row["unreadable"]: break
                    print(json.dumps(row),file=sys.stderr)
                    time.sleep(.02)
                assert not row["unreadable"],row
                rows.append(row)
                print(json.dumps(dict(cycle=i+1,**row)),flush=True)
            proc.terminate()
            text=proc.communicate(timeout=5)[0]
            assert not proc.returncode,text
            final=json.loads(next(line for line in text.splitlines() if line.startswith('{"frames"')))
            print(json.dumps(final))
            assert final['released']==final['delivered']>=cycles*60
            assert final['stop_leases']==0
            assert len({r['fd_count'] for r in rows[2:]})==1
            assert len({r['start_ticks'] for r in rows})==1
        finally:
            if proc.poll() is None: proc.kill()
            proc.wait()
