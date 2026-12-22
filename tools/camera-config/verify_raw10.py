"""Verify the deployed RAW10 path using metadata only."""
from pathlib import Path
import hashlib,json,re,subprocess,time
ROOT=Path('/home/kickpi/RK3576项目')
STATE=ROOT/'tools/camera-config'
isp=Path('/proc/rkisp-vir2')
a=time.monotonic();before=isp.read_text();n0=int(re.search(r'Isp online frame:(\d+)',before).group(1))
time.sleep(4)
b=time.monotonic();after=isp.read_text();n1=int(re.search(r'Isp online frame:(\d+)',after).group(1))
clock=next(line.strip() for line in Path('/sys/kernel/debug/clk/clk_summary').read_text().splitlines() if 'clk_mipi_cameraout_m2' in line)
result={'boot_after':Path('/proc/sys/kernel/random/boot_id').read_text().strip(),
        'driver':Path('/sys/bus/i2c/devices/8-001a/driver').resolve().name,
        'input_fps':(n1-n0)/(b-a),'mclk':clock,
        'isp_input':next(line for line in after.splitlines() if line.startswith('Input ')),
        'isp_output':next(line for line in after.splitlines() if line.startswith('Output ')),
        'service':subprocess.check_output(['systemctl','show','rk3576-drm-preview.service','-p','ActiveState','-p','NRestarts'],text=True).strip(),
        'ui_sha256':hashlib.sha256((ROOT/'build/qt-ui-k7/video_ui-drm').read_bytes()).hexdigest(),
        'ui_has_retired_profiles':any(name in (ROOT/'src/display/VideoInputPanel.qml').read_text() for name in ['1080p88','1080p90']),
        'sensor_controls':subprocess.check_output(['v4l2-ctl','-d','/dev/v4l-subdev9','--get-ctrl=link_frequency,pixel_rate,horizontal_blanking,vertical_blanking'],text=True),
        'remote':json.loads(Path('/run/user/1000/rk3576-drm-remote/ready.json').read_text()),
        'kernel_flashed':False,'audio_requested':False,'recording_requested':False}
assert result['driver']=='imx415'
assert 'SGBRG10_1X10' in result['isp_input']
assert 'Size:1920x1080' in result['isp_output']
assert 58<result['input_fps']<62
assert '24000000' in clock and clock.endswith('Y')
assert not result['ui_has_retired_profiles']
assert result['remote']['frames']>0
assert not result['remote']['local_video_rga']
(STATE/'raw10-verification.json').write_text(json.dumps(result,ensure_ascii=False,indent=2))
print(json.dumps(result,ensure_ascii=False,indent=2))
