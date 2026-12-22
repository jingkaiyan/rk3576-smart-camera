"""No hardware access. Exercise live G1 owner, ring wrap, replay and kernel join."""
from pathlib import Path
import json
import os
import socket
import struct
import subprocess as sp
import sys
import tempfile
import time

trace, owner, probe = sys.argv[1:]
base = Path(trace).parent
replay = Path(__file__).resolve().parents[2]/'bsp/platform/replay-g2.py'
sys.argv = [sys.argv[0], str(base/'kernel_video_trace_probe')]
from test_kernel_video_trace_probe import stage_fixture


def start(root):
    sock = str(root/'trace.sock')
    proc = sp.Popen([trace,'--duration','2','--socket',sock,'--output',root/'frames.rkt'],
                    stdout=sp.PIPE,text=True)
    for _ in range(200):
        if Path(sock).is_socket():
            return proc,sock
        time.sleep(.01)
    proc.kill()
    raise RuntimeError('trace did not start')


def finish(root,proc):
    result=proc.communicate(timeout=5)[0]
    print(result)
    assert proc.returncode==0
    assert result==sp.check_output([trace,'--replay',root/'frames.rkt'],text=True)
    return json.loads(result)


with tempfile.TemporaryDirectory() as d:
    root=Path(d)
    proc,sock=start(root)
    path=d+'/ipc'
    env=dict(os.environ,K7_FRAME_TRACE=sock,RKROBOT_IPC_BUFFERS='8')
    with sp.Popen([owner,path,'10'],env=env,stdout=sp.PIPE,text=True) as cam:
        try:
            for line in cam.stdout:
                if 'ready generation=' in line:
                    break
            sp.run([probe,path],env=env,check=True,timeout=5)
        finally:
            cam.terminate()
            cam.communicate(timeout=4)
    result=finish(root,proc)
    assert result['owner_rx']['n']>=30 and result['owner_au']['n']>=30
    assert result['unmatched']>=1 or result['sender_loss_lower_bound']
    assert result['owner_ack']['n']>=30 and result['reverse']==0

with tempfile.TemporaryDirectory() as d:
    root=Path(d)
    proc,sock=start(root)
    with socket.socket(socket.AF_UNIX,socket.SOCK_DGRAM) as tx:
        tx.connect(sock)
        tx.send(b'wrong')
        for i in range(33000):
            tx.send(struct.pack('=5Q4I',i+1,1,i+1,int(i==32999),0,i,1,2,1))
        for i in range(300):
            try:
                tx.send(struct.pack('=5Q4I',34000+i,1,i+34000,0,0,i,1,2,1))
            except OSError:
                break
    result=finish(root,proc)
    assert result['overwritten']==488,result
    assert result['trigger_event']==33000 and result['sequence_missing']==1
    assert result['invalid']==1

with tempfile.TemporaryDirectory() as d:
    root=Path(d)
    k=root/'kernel'
    k.mkdir()
    (root/'kernel.status').write_text('ok')
    (root/'boot').write_text('boot')
    (k/'capture.meta').write_text('linux\nboot\nminor=51 tid=529 tgid=123\n')
    (k/'video.trace').write_text(stage_fixture())
    (k/'stats.txt').write_text('overrun: 0\ncommit overrun: 0\ndropped events: 0\n')
    data=root/'frames.rkt'
    data.write_text('RKTRACE1 9 2 0 0\n'
                    '1000200000 7 1 0 0 100 5 123 1\n'
                    '1000300000 7 1 0 2 100 5 42 2\n'
                    '1000900000 7 1 3 0 100 5 42 5\n'
                    '1000400000 7 1 3 0 100 5 42 4\n'
                    '1000500000 8 1 0 0 100 5 42 3\n'
                    '1000500000 7 1 0 0 100 5 43 3\n'
                    '1000500000 7 1 0 0 100 5 43 3\n'
                    '1000100000 7 1 0 0 100 5 44 3\n'
                    '1000700000 0 0 1 0 0 0 42 6\n')
    cmd=[sys.executable,replay,root,base]
    result=json.loads(sp.check_output(cmd))
    r=result['app']
    assert result['sessions']['7']['owner_pids']==[123] and result['sessions']['8']['owner_ack']['n']==0
    assert r['input_au']['p99_us']==500 and r['owner_ack']['n']==1
    assert r['duplicates']==r['unmatched']==r['reverse']==r['missing_start']==1
    assert result['dq_owner']['p50_us']==97 and r['sender_loss_lower_bound']==2
    (root/'boot').write_text('other')
    assert sp.run(cmd,stderr=sp.PIPE).returncode
    data.write_text('RKTRACE1 2 0 0 0\n')
    assert sp.run([trace,'--replay',data]).returncode==2
