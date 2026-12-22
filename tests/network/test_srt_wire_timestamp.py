"""Actual TS PES mutation over SRT; require the right fault and fresh content."""
import argparse
import json
from pathlib import Path
import socket
import subprocess
import tempfile
import time

parser=argparse.ArgumentParser()
parser.add_argument('--receiver',required=True)
parser.add_argument('--sender',required=True)
parser.add_argument('--fixture-binary',required=True)
parser.add_argument('--k7',action='store_true')
parser.add_argument('--evidence-dir')
args=parser.parse_args()
backend=['--k7'] if args.k7 else []

def stop(process):
    if process is not None and process.poll() is None:
        process.terminate()
        try:process.wait(timeout=4)
        except subprocess.TimeoutExpired:
            process.kill();process.wait()

def wait_generation(path,generation,process):
    deadline=time.monotonic()+14
    while time.monotonic()<deadline:
        if path.exists() and path.read_text().strip()==str(generation):return
        if process.poll() is not None:raise AssertionError('receiver exited before expected generation')
        time.sleep(.02)
    raise AssertionError('generation readiness deadline exceeded')

def report(path):
    lines=[line for line in path.read_text().splitlines() if line.startswith('{')]
    if not lines:raise AssertionError(path.read_text()[-2000:])
    return json.loads(lines[-1])

with tempfile.TemporaryDirectory(prefix='rk3576-wire-timestamp-') as temporary:
    base=Path(args.evidence_dir) if args.evidence_dir else Path(temporary)
    base.mkdir(parents=True,exist_ok=True)
    fixture=base/'reference.ts'
    generation=subprocess.run([args.fixture_binary,*backend,'--output',str(fixture)],
                              capture_output=True,text=True,timeout=30)
    assert generation.returncode==0,generation.stdout+generation.stderr
    results=[]
    for label,jump,expect_success in (('forward',3000,True),('healthy-control',0,False)):
        with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as reserved:
            reserved.bind(('127.0.0.1',0));port=reserved.getsockname()[1]
        receiver_uri=f'srt://127.0.0.1:{port}?mode=listener&latency=80'
        sender_uri=f'srt://127.0.0.1:{port}?mode=caller&latency=80'
        ready=Path(temporary)/(label+'.ready')
        receiver=first=second=None
        with (base/(label+'-receiver.log')).open('w') as rx, \
             (base/(label+'-fault-sender.log')).open('w') as tx1, \
             (base/(label+'-clean-sender.log')).open('w') as tx2:
            try:
                receiver=subprocess.Popen([args.receiver,*backend,'--uri',receiver_uri,
                    '--ready-file',str(ready)],stdout=rx,stderr=subprocess.STDOUT)
                wait_generation(ready,1,receiver)
                first=subprocess.Popen([args.sender,'--input',str(fixture),'--uri',sender_uri,
                    '--jump-ms',str(jump)],stdout=tx1,stderr=subprocess.STDOUT)
                if expect_success:
                    wait_generation(ready,0,receiver)
                    stop(first)
                    tx1.flush()
                    mutation=report(base/(label+'-fault-sender.log'))
                    assert mutation['injected'] and not mutation['mutation_error'],mutation
                    assert mutation['invalid_blocks']==0,mutation
                    assert (mutation['after_pts_90k']-mutation['before_pts_90k'])%(1<<33)==270000,mutation
                    Path(str(ready)+'.resume').write_text('replace publisher\n')
                    wait_generation(ready,2,receiver)
                    second=subprocess.Popen([args.sender,'--input',str(fixture),'--uri',sender_uri,
                        '--jump-ms','0'],stdout=tx2,stderr=subprocess.STDOUT)
                    receiver.wait(timeout=14)
                    rx.flush()
                    result=report(base/(label+'-receiver.log'))
                    assert receiver.returncode==0 and result['passed'],result
                    assert result['fault']=='forward_jump' and result['retryable'],result
                    assert result['source_instances']==2 and result['retries']==1,result
                    assert result['first_consumer_timestamp_errors']==0,result
                    assert result['recovered_video_markers']==result['recovered_audio_markers']==3,result
                    assert result['recovered_content_error_ms']<=40,result
                    assert all(result[key]==0 for key in ('old_video_subscribers','old_audio_subscribers',
                               'new_video_subscribers','new_audio_subscribers')),result
                    assert not result['retry_wait_after_cancel'],result
                    results.append({'case':label,'mutation':mutation,'receiver':result})
                else:
                    receiver.wait(timeout=15)
                    rx.flush()
                    assert receiver.returncode!=0,'healthy stream falsely satisfied the fault oracle'
                    assert ready.read_text().strip()=='1','healthy input unexpectedly caused a retry'
                    assert 'timestamp fault' not in (base/(label+'-receiver.log')).read_text(), \
                        'healthy input was incorrectly rejected by the timestamp guard'
                    stop(first);tx1.flush()
                    mutation=report(base/(label+'-fault-sender.log'))
                    assert not mutation['injected'] and not mutation['mutation_error'],mutation
                    assert mutation['transport_eos'] and mutation['video_pes']==210,mutation
                    results.append({'case':label,'fault_oracle_correctly_rejected':True,'mutation':mutation})
                print(json.dumps(results[-1]),flush=True)
            except Exception:
                rx.flush();tx1.flush();tx2.flush()
                print((base/(label+'-receiver.log')).read_text()[-3000:],flush=True)
                raise
            finally:
                stop(receiver);stop(first);stop(second)
    (base/'summary.json').write_text(json.dumps(results,indent=2))
