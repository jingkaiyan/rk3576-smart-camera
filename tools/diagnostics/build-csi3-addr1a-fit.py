from pathlib import Path
import hashlib
import json
import shutil
import struct
import subprocess
from fdt_inspect import parse,cells

base=Path('/home/jky/RK3576项目/build/imx415-sdk-reference/deploy-csi3-addr1a-20261021')
build=Path('/home/jky/RK3576项目/build/imx415-sdk-build')
source_manifest=json.loads((base/'original-manifest.json').read_text())
log=[]
def run(args,cwd=None):
    result=subprocess.run([str(a) for a in args],cwd=cwd,check=True,capture_output=True,text=True)
    log.append({'command':[str(a) for a in args],'stdout':result.stdout,'stderr':result.stderr})
    return result.stdout

paths={'sensor0':'/i2c@2ac70000/imx415_0@37','sensor1':'/i2c@2ac80000/imx415_1@37',
       'sensor3':'/i2c@2acb0000/imx415_3@37','provider':'/vcc-mipidcphy3-regulator',
       'group':'/pinctrl/cam_clk2/csi3-hostmclk-pins'}

def patch_dtb(source,dest):
    original,_=parse(source.read_bytes())
    for path in paths.values():
        if path!=paths['group']:
            assert path in original,path
    def phandle(path):
        return cells(original[path]['phandle'])[0]
    new_phandle=max(cells(v)[0] for node in original.values() for k,v in node.items() if k in ('phandle','linux,phandle'))+1
    shutil.copy2(source,dest)
    def put(node,prop,values=None,kind='x'):
        args=['fdtput','-t',kind,dest,node,prop]
        if values is not None:
            args += [format(v,'x') if isinstance(v,int) and kind=='x' else str(v) for v in values]
        run(args)
    for key in ('sensor0','sensor1','provider'):
        put(paths[key],'status',['disabled'],'s')
    run(['fdtput','-p','-c',dest,paths['group']])
    put(paths['group'],'phandle',[new_phandle])
    put(paths['group'],'rockchip,pins',[4,1,3,phandle('/pinctrl/pcfg-pull-none')])
    sensor=paths['sensor3']
    put(sensor,'status',['okay'],'s')
    put(sensor,'clocks',[phandle('/clock-controller@27200000'),58])
    put(sensor,'assigned-clocks',[phandle('/clock-controller@27200000'),58])
    put(sensor,'assigned-clock-rates',[24000000])
    put(sensor,'pinctrl-names',['default'],'s')
    put(sensor,'pinctrl-0',[new_phandle])
    put(sensor,'reset-gpios',[phandle('/pinctrl/gpio@2ae40000'),21,1])
    put(sensor,'power-gpios',[phandle('/pinctrl/gpio@27320000'),23,1])
    put(sensor,'rockchip,diagnostic-address-check')
    if 'avdd-supply' in original[sensor]:
        run(['fdtput','-d',dest,sensor,'avdd-supply'])
    put(sensor,'reg',[0x1a])
    dest.write_bytes(dest.read_bytes().replace(b'imx415_3@37',b'imx415_3@1a'))
    new_sensor=sensor.replace('@37','@1a')
    patched,_=parse(dest.read_bytes())
    allowed={paths[k] for k in ('sensor0','sensor1','sensor3','provider','group')}
    changes=[]
    for node in original.keys()|patched.keys():
        if original.get(node)!=patched.get(node):
            assert node in allowed or node==new_sensor or node.startswith(sensor+'/') or node.startswith(new_sensor+'/') or node=='/__symbols__',('Unexpected DT change',node)
            if node=='/__symbols__':
                assert {k for k in original[node].keys()|patched[node].keys() if original[node].get(k)!=patched[node].get(k)} <= {'imx415_3','imx415_out3'}
            changes.append(node)
    sensor=new_sensor
    assert cells(patched[sensor]['reg'])==[0x1a]
    assert cells(patched[sensor]['assigned-clock-rates'])==[24000000]
    assert patched[paths['provider']]['status']==b'disabled\0'
    assert 'avdd-supply' not in patched[sensor]
    return changes

patches={}
fdt=base/'fdt-csi3.dtb'
patches['FIT fdt']=patch_dtb(base/'fdt.original',fdt)
res=base/'resource-csi3'
res.mkdir(exist_ok=False)
for old in (base/'resource-original').iterdir():
    if old.suffix=='.dtb':
        patches[old.name]=patch_dtb(old,res/old.name)
    else:
        shutil.copy2(old,res/old.name)
files=sorted(res.iterdir(),key=lambda p:(p.name!='rk-kernel.dtb',p.name))
resource=base/'resource-csi3.img'
run([base/'resource_tool','--pack','--image='+str(resource),'--root='+str(res),*files])
unpacked=base/'resource-verified'
run([base/'resource_tool','--unpack','--image='+str(resource),unpacked])
assert {p.name for p in unpacked.iterdir()}=={p.name for p in files}
for file in files:
    assert file.read_bytes()==(unpacked/file.name).read_bytes(),file.name

kernel=build/'kernel-out/arch/arm64/boot/Image'
# Only use the newly built opt-in diagnostic kernel, not a stale previous Image.
assert kernel.stat().st_mtime > (build/'kernel-6.1/drivers/media/i2c/imx415.c').stat().st_mtime
its=f'''/dts-v1/;
/ {{
    description = "K7 CSI3 host24 diagnostic FIT";
    version = <0>;
    totalsize = <0>;
    images {{
        fdt {{
            data = /incbin/("{fdt}");
            type = "flat_dt"; arch = "arm64"; compression = "none"; load = <0xffffff00>;
            hash {{ algo = "sha256"; }};
        }};
        kernel {{
            data = /incbin/("{kernel}");
            type = "kernel"; arch = "arm64"; os = "linux"; compression = "none";
            entry = <0xffffff01>; load = <0xffffff01>;
            hash {{ algo = "sha256"; }};
        }};
        resource {{
            data = /incbin/("{resource}");
            type = "multi"; arch = "arm64"; compression = "none";
            hash {{ algo = "sha256"; }};
        }};
    }};
    configurations {{
        default = "conf";
        conf {{
            rollback-index = <0>; fdt = "fdt"; kernel = "kernel"; multi = "resource";
            signature {{ algo = "sha256,rsa2048"; padding = "pss"; key-name-hint = "dev";
                         sign-images = "fdt", "kernel", "multi"; }};
        }};
    }};
}};
'''
(base/'boot-csi3.its').write_text(its)
fit=base/'boot-csi3-fit.img'
run(['mkimage','-E','-p','0x800','-f',base/'boot-csi3.its',fit])
data=bytearray(fit.read_bytes())
data.extend(b'\0'*((-len(data))%512))
nodes,locations=parse(data)
offset,length=locations[('/','totalsize')]
assert length==4
struct.pack_into('>I',data,offset,len(data))
fit.write_bytes(data)
nodes,_=parse(data)
for name,expected in {'fdt':fdt,'kernel':kernel,'resource':resource}.items():
    node=nodes['/images/'+name]
    position=cells(node['data-position'])[0]
    size=cells(node['data-size'])[0]
    payload=bytes(data[position:position+size])
    assert payload==expected.read_bytes(),name
    assert hashlib.sha256(payload).digest()==nodes['/images/'+name+'/hash']['value'],name
assert 'value' not in nodes['/configurations/conf/signature']
run(['mkimage','-l',fit])
assert len(data)<64*1024*1024
partition=base/'boot-csi3-partition.img'
partition.write_bytes(data+b'\0'*(64*1024*1024-len(data)))
record={'assumptions':{'mclk':'board output 24MHz per user instruction','reset':'GPIO4_C5 active low','pwdn':'GPIO0_C7 high means power-down','address':'0x1a confirmed by successful 0x311a=0xe0 read with host 24MHz'},
        'source_boot_sha256':source_manifest['source_boot_sha256'],
        'expected_current_boot_sha256':'9829a733b3b770863a0b4a05efe9d6fa32f4342437479383e3cbc0e3c07ff5ff',
        'partition_sha256':hashlib.sha256(partition.read_bytes()).hexdigest(),
        'fit_sha256':hashlib.sha256(data).hexdigest(), 'fit_bytes':len(data),
        'kernel_sha256':hashlib.sha256(kernel.read_bytes()).hexdigest(),
        'changed_dtb_nodes':patches,'payload_hashes_verified':True,'resource_roundtrip_verified':True,
        'other_dtb_properties_preserved':True,'deployed':False}
(base/'deployment-manifest.json').write_text(json.dumps(record,indent=2)+'\n')
(base/'build-fit-verification-log.json').write_text(json.dumps(log,indent=2)+'\n')
print(json.dumps(record,indent=2))
