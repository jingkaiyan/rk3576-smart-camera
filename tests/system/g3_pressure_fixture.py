"""Build an isolated ARM replay executable. No test inputs in product targets."""
from pathlib import Path
import subprocess
import shlex

root=Path.cwd()
build=root/'build/bsp-display-app'
target=build/'CMakeFiles/monitor_service.dir'
out=root/'build/g3final'
out.mkdir(exist_ok=True,parents=True)
original=Path('src/system/monitor_service.cpp').read_text()
needle='const auto load=adaptive?sensors.sample(seconds):VisionLoad{};'
assert original.count(needle)==1
source=original.replace(needle,'''auto load=adaptive?sensors.sample(seconds):VisionLoad{};
            static unsigned step=0;
            ++step;
            if(step>=8 && step<=10)load.ddr=90;
            if(step>=19 && step<=21)load.busy_io=92;
            if(step>=30 && step<=32)load.buffers=2;
            if(step>=41 && step<=43)load.npu=97;
            std::cerr<<"fixture_step="<<step<<" ";''')
source=source.replace('adaptive?scene.finish():budget.ceiling()','adaptive?60u:budget.ceiling()')
(out/'pressure.cpp').write_text(source)
flags=[shlex.split(line.split(' = ',1)[1]) for line in (target/'flags.make').read_text().splitlines()
       if line.startswith('CXX_') and ' = ' in line]
args=shlex.split((target/'link.txt').read_text())
obj=out/'pressure.o'
subprocess.run([*args[:2],*sum(flags,[]),'-c',out/'pressure.cpp','-o',obj],cwd=build,check=True)
args[args.index('CMakeFiles/monitor_service.dir/src/system/monitor_service.cpp.o')]=obj
args[args.index('-o')+1]=out/'pressure'
subprocess.run(args,cwd=build,check=True)
