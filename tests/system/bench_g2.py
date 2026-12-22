"""Compare child CPU time per ACK on synthetic DMA, including process startup."""
import json
import os
from pathlib import Path
import resource
from statistics import median
import subprocess as sp
import sys
import tempfile
import time


def cpu():
    r = resource.getrusage(resource.RUSAGE_CHILDREN)
    return r.ru_utime+r.ru_stime


def trial(root, binaries, mode):
    env = os.environ.copy()
    env.pop('K7_FRAME_TRACE',None)
    env['RKROBOT_IPC_BUFFERS']='8'
    if mode!='off':
        env['K7_FRAME_TRACE']=str(root/'trace')
    path = str(root/'ipc')
    rec=None
    if mode=='on':
        rec=sp.Popen([binaries/'rkcam-trace','--duration','1','--socket',root/'trace',
                      '--output',root/'trace.rkt'],stdout=sp.PIPE,stderr=sp.PIPE,text=True)
        for _ in range(100):
            if (root/'trace').is_socket():
                break
            time.sleep(.005)
    before=cpu()
    with sp.Popen([binaries/'g1_mock_owner',path,'10'],env=env,stdout=sp.PIPE,text=True) as cam:
        try:
            for line in cam.stdout:
                if 'ready generation=' in line:
                    break
            sp.run([binaries/'g2_receiver',path],env=env,check=True,timeout=5)
        finally:
            cam.terminate()
            out=cam.communicate(timeout=4)[0]
    used=cpu()-before
    state=json.loads(next(line for line in out.splitlines() if line.startswith('{"frames":')))
    assert not state['failed'] and state['released']==state['delivered']>=60
    if rec:
        stats, cost=rec.communicate(timeout=4)
        assert rec.returncode==0 and json.loads(stats)['owner_au']['n']>0
        print(cost.strip())
    return used*1e6/state['released']


samples={key:[] for key in ('off','on','absent')}
for i in range(5):
    for mode in list(samples)[::(-1)**i]:
        with tempfile.TemporaryDirectory() as folder:
            samples[mode].append(round(trial(Path(folder),Path(sys.argv[1]),mode),1))
print(samples)
print('child CPU us/ack including startup', {k:median(v) for k,v in samples.items()})
