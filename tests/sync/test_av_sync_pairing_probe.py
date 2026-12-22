import json,subprocess,sys,tempfile
from pathlib import Path
binary=sys.argv[1]
with tempfile.TemporaryDirectory(prefix='rk-av-events-') as name:
 p=Path(name)/'events.tsv'
 for offset,code,measured in [(20000000,0,True),(-70000000,1,True),(100000000,1,True),(None,2,False)]:
  rows=[] if offset is None else [f'{t} {t+16666667} {t+offset} {t+offset+1000000}' for t in [1000000000,3170000000,5830000000]]
  p.write_text('\n'.join(rows)+'\n')
  run=subprocess.run([binary,str(p)],capture_output=True,text=True,timeout=5)
  assert run.returncode==code,(run.returncode,run.stderr)
  result=json.loads(run.stdout)
  assert result['measured']==measured and result['passed']==(code==0),result
  if not measured: assert result['maximum_error_ms'] is None and result['median_offset_ms'] is None,result
  elif offset<0: assert result['median_offset_ms']<0,result
  elif offset>50000000: assert result['median_offset_ms']>0,result
  print(json.dumps({'injected_ns':offset,'result':result}),flush=True)
 for text in ['1 2 3\n','1 2 3 4 extra\n','9223372036854775808 2 3 4\n']:
  p.write_text(text)
  run=subprocess.run([binary,str(p)],capture_output=True,text=True,timeout=5)
  assert run.returncode==2 and not run.stdout,(run.stdout,run.stderr)
 print('malformed annotation inputs rejected')
