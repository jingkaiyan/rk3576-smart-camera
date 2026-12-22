"""Exercise the actual capture owner and fault client using synthetic RAM descriptors."""
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

owner, probe = sys.argv[1:]
generations = set()
for mode in ('stale','duplicate','slot','sequence','crash','hang','healthy'):
    with tempfile.TemporaryDirectory() as root:
        path = root + '/ipc'
        env = {**os.environ,'RKROBOT_IPC_BUFFERS':'8','K7_LEASE_STATS':'1'}
        for name in ('K7_CAPTURE_ROLE','RKROBOT_DMA_READY_FD','RKROBOT_UPLINK_SIZE'):
            env.pop(name,None)
        with subprocess.Popen([owner,path,'10'],env=env,stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT,text=True) as proc:
            try:
                initial = ''
                while 'service ready generation=' not in initial:
                    line = proc.stdout.readline()
                    assert line, initial
                    initial += line
                generation = initial.split('ready generation=')[1].split()[0]
                assert generation not in generations
                generations.add(generation)
                if mode == 'healthy':
                    # Idle client must lose admission without impacting a valid consumer.
                    with socket.socket(socket.AF_UNIX,socket.SOCK_SEQPACKET) as idle:
                        idle.settimeout(5)
                        idle.connect(path)
                        assert idle.recv(64)==b''
                    pair=[subprocess.Popen([probe,path,mode]) for _ in range(2)]
                    try:
                        for child in pair:
                            assert child.wait(6)==0
                    finally:
                        for child in pair:
                            if child.poll() is None: child.kill()
                            child.wait()
                else:
                    rc=subprocess.run([probe,path,mode],timeout=6).returncode
                    assert rc==(55 if mode=='crash' else 0),rc
                failed = mode in ('crash','hang')
                if not failed:
                    assert proc.poll() is None
                    proc.terminate()
                output = proc.communicate(timeout=4)[0]
                assert proc.returncode==int(failed),output
                state=json.loads(next(line for line in output.splitlines()
                                      if line.startswith('{"frames":')))
                print(mode,state,flush=True)
                assert state['failed']==failed
                if failed:
                    assert state['stop_leases']>0 and state['released']==0
                    assert state['lease_timeouts']==int(mode=='hang')
                    assert state['delivered']==state['stop_leases']
                else:
                    assert state['stop_leases']==0
                    assert state['released']==state['delivered'] >= (120 if mode=='healthy' else 60)
                    assert state['duplicate_ack']==int(mode=='duplicate')
                    assert state['invalid_ack']==int(mode in ('slot','sequence'))
                    assert state['stale_ack']==int(mode=='stale')
                    assert state['expired_hello']==int(mode=='healthy')
            finally:
                if proc.poll() is None: proc.kill()
                proc.wait()
