from pathlib import Path
import json, subprocess, time
root=Path('/home/kickpi/RK3576项目')
boot=Path('/proc/sys/kernel/random/boot_id').read_text().strip()
result={'boot_before':boot,'cycles':[]}
for cycle in range(2):
    subprocess.run(['systemctl','stop','rk3576-drm-preview.service'],check=True,timeout=75)
    desktop=subprocess.check_output(['systemctl','is-active','display-manager.service'],text=True).strip()
    listeners=subprocess.check_output(['ss','-ltnp'],text=True)
    result['cycles'].append({'cycle':cycle+1,'desktop_after_stop':desktop,'desktop_vnc_listening':':5900' in listeners})
    subprocess.run(['systemctl','start','rk3576-drm-preview.service'],check=True,timeout=30)
    time.sleep(12)
    state=subprocess.check_output(['systemctl','show','rk3576-drm-preview.service','-p','ActiveState','-p','NRestarts'],text=True)
    metadata=json.loads(Path('/run/user/1000/rk3576-drm-remote/ready.json').read_text())
    result['cycles'][-1].update(service=state.strip(),remote_frames=metadata['frames'],boot_id=Path('/proc/sys/kernel/random/boot_id').read_text().strip())
result['boot_after']=Path('/proc/sys/kernel/random/boot_id').read_text().strip()
(root/'tools/qt-stability/restart-cycle-result.json').write_text(json.dumps(result,indent=2))
print(json.dumps(result,indent=2))
