"""Build a disposable RK3576 monitor with bounded worker stalls, outside product targets."""
from pathlib import Path
import shlex
import subprocess

root = Path(__file__).resolve().parents[2]
out = root/'build/g3'
out.mkdir(exist_ok=True)
build = root/'build/bsp-display-app'
worker = build/'CMakeFiles/rkrobot_detection_worker.dir'
source = (root/'src/ai/detection_worker.cpp').read_text()
marker = 'auto boxes = model.infer(data, size, aspect);'
assert source.count(marker)==1
delay = """// Simulate slow inference on independent tensor slots. Never stall capture.
                    static const auto start_us = g_get_monotonic_time();
                    const auto elapsed = (g_get_monotonic_time()-start_us)/1000000;
                    if ((elapsed>=18 && elapsed<23) || (elapsed>=50 && elapsed<55)
                        || (elapsed>=95 && elapsed<100))
                        g_usleep(22000);
                    """
(out/'slow.cpp').write_text(source.replace(marker,delay+marker))
flags = {}
for line in (worker/'flags.make').read_text().splitlines():
    if line.startswith('CXX_'):
        key, value = line.split(' = ',1)
        flags[key] = shlex.split(value)
link = shlex.split((build/'CMakeFiles/monitor_service.dir/link.txt').read_text())
assert link[1].startswith('--sysroot=')
subprocess.run(link[:2]+flags['CXX_DEFINES']+flags['CXX_INCLUDES']+flags['CXX_FLAGS']+
               ['-c',out/'slow.cpp','-o',out/'slow.o'],cwd=build,check=True)
link[link.index('librkrobot_detection_worker.a')] = out/'slow.o'
link[link.index('-o')+1] = out/'delay'
subprocess.run(link,cwd=build,check=True)
