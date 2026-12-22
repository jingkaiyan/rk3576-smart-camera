from pathlib import Path
import importlib.util,subprocess,json,time,os,re,signal,traceback
base=Path.home()/'rkrobot-stage5'
spec=importlib.util.spec_from_file_location('client',base/'control_client.py')
client=importlib.util.module_from_spec(spec);spec.loader.exec_module(client)
root=base/time.strftime('verification-%Y%m%d-%H%M%S')
root.mkdir(mode=0o700)
print('RESULT_DIR='+str(root),flush=True)
processes=[];transcript=[];counter=0;results={}
def command(args,name):
    r=subprocess.run(args,text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    (root/name).write_text(r.stdout)
    return r
original=command(['v4l2-ctl','-d','/dev/video51','--get-fmt-video'],'camera-before.txt')
dimensions=re.search(r'Width/Height\s*:\s*(\d+)/(\d+)',original.stdout)
pixel=re.search(r"Pixel Format\s*:\s*'([^']+)'",original.stdout)
assert dimensions and pixel
restore='width=%s,height=%s,pixelformat=%s'%(*dimensions.groups(),pixel.group(1))
assert command(['alsactl','-f',str(root/'alsa-before.state'),'store','0'],'alsa-save.txt').returncode==0
command(['amixer','-c','0','contents'],'mixer-before.txt')
pulse='alsa_input.platform-es8388-sound.HiFi__hw_rockchipes8388__source'

def start_service(name):
    runtime=root/(name+'-runtime');runtime.mkdir(mode=0o700)
    artifacts=root/(name+'-artifacts');artifacts.mkdir(mode=0o700)
    stdout=(root/(name+'-stdout.log')).open('w')
    stderr=(root/(name+'-stderr.log')).open('w')
    process=subprocess.Popen([str(base/'rk3576'),'--socket',str(runtime/'control.sock'),
        '--backend','k7-recording','--artifact-dir',str(artifacts)],stdout=stdout,stderr=stderr)
    processes.append((process,stdout,stderr))
    deadline=time.monotonic()+8
    while time.monotonic()<deadline:
        for line in (root/(name+'-stdout.log')).read_text().splitlines():
            try: ready=json.loads(line)
            except ValueError: continue
            if ready.get('ready'):
                assert ready['backend']=='k7_imx415_mpp_h265_aac_recorder'
                return dict(socket=str(runtime/'control.sock'),process=process,artifacts=artifacts)
        if process.poll() is not None: raise RuntimeError((root/(name+'-stderr.log')).read_text())
        time.sleep(.05)
    raise TimeoutError('service readiness timeout')

def rpc(service,kind,task=None,**extra):
    global counter
    counter+=1
    req=dict(schema_version=1,caller_instance_id='stage5-board-test',request_id='q'+str(counter),command_type=kind)
    if task: req.update(task_id=task['task_id'],runtime_epoch=task['runtime_epoch'])
    req.update(extra)
    response=client.exchange(service['socket'],req)
    transcript.append(dict(request=req,response=response))
    return response

def wait(service,task,predicate,timeout=12):
    deadline=time.monotonic()+timeout
    while time.monotonic()<deadline:
        response=rpc(service,'get',task)
        assert response['ok'],response
        if predicate(response): return response
        time.sleep(.04)
    raise TimeoutError('task did not reach expected state')

def record(service,duration,ttl=10000):
    r=rpc(service,'start',ttl_ms=ttl,arguments=dict(duration_ms=duration))
    assert r['ok'],r
    return r

terminal=lambda r:r['state'] in ['Completed','Cancelled','Failed']
try:
    assert command(['pactl','suspend-source',pulse,'1'],'pulse-suspend.txt').returncode==0
    primary=start_service('primary');secondary=start_service('secondary')
    invalid=rpc(primary,'start',ttl_ms=5000,arguments=dict(video_buffers=30,audio_buffers=50))
    assert not invalid['ok'] and invalid['error']=='InvalidArgument',invalid
    first=record(primary,5000,12000)
    running=wait(primary,first,lambda r:r['state']=='Running' or terminal(r))
    assert running['state']=='Running',running
    fds={}
    for f in Path('/proc/%d/fd'%primary['process'].pid).iterdir():
        try:fds[f.name]=os.readlink(f)
        except FileNotFoundError:pass
    results['hardware_fds']=fds
    assert '/dev/mpp_service' in fds.values(),fds
    assert '/dev/snd/pcmC0D0c' in fds.values(),fds
    assert running['recording']['clock']=='GstAudioSrcClock',running
    assert rpc(primary,'preview',first,arguments=dict(enabled=True))['ok']
    attached=wait(primary,first,lambda r:r.get('recording',{}).get('preview_attached') or terminal(r))
    assert attached['recording']['preview_attached'],attached
    assert rpc(primary,'preview',first,arguments=dict(enabled=False))['ok']
    detached=wait(primary,first,lambda r:not r.get('recording',{}).get('preview_pending'))
    assert not detached['recording']['preview_attached'],detached
    rival=record(secondary,1000)
    rejected=wait(secondary,rival,terminal)
    assert rejected['state']=='Failed' and 'camera already leased' in rejected['detail'],rejected
    results['exclusive_camera']=rejected
    completed=wait(primary,first,terminal)
    assert completed['state']=='Completed' and completed.get('artifact'),completed
    results['normal_recording']=completed
    cancelled=record(primary,3000)
    running=wait(primary,cancelled,lambda r:r['state']=='Running' or terminal(r))
    assert running['state']=='Running',running
    assert rpc(primary,'cancel',cancelled)['ok']
    outcome=wait(primary,cancelled,terminal)
    assert outcome['state']=='Cancelled' and not outcome.get('artifact'),outcome
    results['cancel']=outcome
    timed=record(primary,3000,700)
    outcome=wait(primary,timed,terminal)
    assert outcome['state']=='Failed' and outcome['task_error']=='Deadline',outcome
    results['deadline']=outcome
    restarted=record(primary,1000)
    outcome=wait(primary,restarted,terminal)
    assert outcome['state']=='Completed' and outcome.get('artifact'),outcome
    results['restart']=outcome
    results['passed']=True
except Exception:
    results['passed']=False
    results['exception']=traceback.format_exc()
    print(results['exception'],flush=True)
finally:
    for process,stdout,stderr in reversed(processes):
        if process.poll() is None:process.send_signal(signal.SIGTERM)
        try:process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            process.kill();process.wait();results['forced_kill']=True;results['passed']=False
        stdout.close();stderr.close()
    results['alsa_restore_code']=command(['alsactl','-f',str(root/'alsa-before.state'),'restore','0'],'alsa-restore.txt').returncode
    results['pulse_resume_code']=command(['pactl','suspend-source',pulse,'0'],'pulse-resume.txt').returncode
    results['camera_restore_code']=command(['v4l2-ctl','-d','/dev/video51','--set-fmt-video='+restore],'camera-restore.txt').returncode
    command(['amixer','-c','0','contents'],'mixer-after.txt')
    results['mixer_restored']=(root/'mixer-before.txt').read_bytes()==(root/'mixer-after.txt').read_bytes()
    (root/'transcript.json').write_text(json.dumps(transcript,indent=2))
    (root/'results.json').write_text(json.dumps(results,indent=2))
    print(json.dumps(results,indent=2),flush=True)
    print('RESULT_DIR='+str(root),flush=True)
raise SystemExit(0 if results.get('passed') else 1)
