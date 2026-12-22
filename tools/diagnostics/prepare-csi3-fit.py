from pathlib import Path
import hashlib
import json
import subprocess

reference=Path('/home/jky/RK3576项目/build/imx415-sdk-reference')
kernel=Path('/home/jky/RK3576项目/build/imx415-sdk-build/kernel-6.1')
out=reference/'deploy-csi3-host24-20261021'
out.mkdir(exist_ok=False)
boot=reference/'boot-original.img'
image=boot.read_bytes()

def run(args):
    return subprocess.check_output([str(v) for v in args],text=True)

def get(file,node,prop,kind='s'):
    return run(['fdtget','-t',kind,file,node,prop]).strip()

manifest={'source_boot_sha256':hashlib.sha256(image).hexdigest(),'payloads':{}}
for name in run(['fdtget','-l',boot,'/images']).splitlines():
    node='/images/'+name
    position=int(get(boot,node,'data-position','u'))
    size=int(get(boot,node,'data-size','u'))
    data=image[position:position+size]
    assert len(data)==size
    expected=''.join(f'{int(v,16):08x}' for v in get(boot,node+'/hash','value','x').split())
    actual=hashlib.sha256(data).hexdigest()
    assert actual==expected,(name,actual,expected)
    (out/(name+'.original')).write_bytes(data)
    manifest['payloads'][name]={'size':size,'sha256':actual}
sign_props=run(['fdtget','-p',boot,'/configurations/conf/signature']).splitlines()
assert 'value' not in sign_props, 'Original FIT is signed; do not replace without signing keys'
(out/'original-manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
resource_tool=out/'resource_tool'
subprocess.run(['gcc','-O2',str(kernel/'scripts/resource_tool.c'),'-o',str(resource_tool)],check=True)
print(run([resource_tool,'--unpack','--image='+str(out/'resource.original'),out/'resource-original']))
fdt=out/'fdt.original'
for label in ('imx415_0','imx415_1','imx415_3','gpio0','gpio4','cru','pinctrl','pcfg_pull_none','vcc_mipidphy3'):
    print(label,get(fdt,'/__symbols__',label))
for file in (out/'resource-original').rglob('*'):
    if file.is_file():
        print('RESOURCE',file.relative_to(out),file.stat().st_size,hashlib.sha256(file.read_bytes()).hexdigest())
print('OUT='+str(out))
