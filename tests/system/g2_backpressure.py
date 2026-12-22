"""Hold the trace socket unread until senders report drops. No DMA hardware."""
import json
import os
from pathlib import Path
import socket
import struct
import subprocess as sp
import sys
import tempfile
import time


def test(binaries):
    with tempfile.TemporaryDirectory() as d, socket.socket(socket.AF_UNIX,socket.SOCK_DGRAM) as sock:
        path=d+'/ipc'
        sock.bind(d+'/trace')
        sock.settimeout(.5)
        with socket.socket(socket.AF_UNIX,socket.SOCK_DGRAM) as filler:
            filler.setsockopt(socket.SOL_SOCKET,socket.SO_SNDBUF,2097152)
            filler.setblocking(False)
            for _ in range(4096):
                try:
                    filler.sendto(b'x',d+'/trace')
                except BlockingIOError:
                    break
            else:
                raise RuntimeError("queue exceeds test budget")
        env=dict(os.environ,K7_FRAME_TRACE=d+'/trace',RKROBOT_IPC_BUFFERS='8')
        with sp.Popen([binaries/'g1_mock_owner',path,'10'],env=env,stdout=sp.PIPE,text=True) as cam:
            try:
                for line in cam.stdout:
                    if 'ready generation=' in line:
                        break
                with sp.Popen([binaries/'g2_receiver',path],env=env) as rx:
                    time.sleep(.15)
                    events=[]
                    while rx.poll() is None and len(events)<600:
                        raw=sock.recv(56)
                        if len(raw)==56:
                            events.append(struct.unpack('=5Q4I',raw))
                    assert rx.wait(4)==0
            finally:
                cam.terminate()
                output=cam.communicate(timeout=4)[0]
        state=json.loads(next(line for line in output.splitlines() if line.startswith('{"frames":')))
        assert state['released']==state['delivered']>=60 and not state['failed']
        drops=sum(event[4] for event in events)
        print('delivered',state['delivered'],'released',state['released'],'trace_drop_lower_bound',drops)
        assert drops>0


if __name__=='__main__':
    test(Path(sys.argv[1]))
