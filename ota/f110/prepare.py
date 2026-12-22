from pathlib import Path
src=Path(__file__).resolve().parent
base=(src.parent/'f14/recipes-core/k7-ota/files/bootctl.c').read_text()
line='if(!strcmp(op,"confirm")) base=active;'
assert base.count(line)==1
out=base.replace('#ifndef HOST_TEST','#ifndef HOST_TEST\n'+(src/'gate.inc').read_text()).replace(line,'if(!strcmp(op,"confirm")) { business_gate(); base=active; }')
Path('bootctl.c').write_text(out)
