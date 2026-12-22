import json
from pathlib import Path
import runpy
import tempfile

analyze=runpy.run_path(str(Path(__file__).resolve().parents[2]/'bsp/platform/g12-leases.py'))['analyze']
with tempfile.TemporaryDirectory() as d:
    p=Path(d)
    (p/'memory.log').write_text(json.dumps(dict(monotonic_ms=0,unique_dmabuf_bytes=1,
        processes=[dict(pid=i,start_ticks=1,dmabuf_refs=[dict(inode=9,bytes=1)]) for i in (1,2)])))
    (p/'frames.csv').write_text('sequence,return_ns\n6,100\n')
    (p/'joined.csv').write_text('generation,token,sequence,ipc_slot\n1,2,6,0\n')
    f=p/'frames.rkt'
    src='RKTRACE1 5 0 0 0\n'+''.join(f'{ns} 1 2 {v} 0 6 0 {pid} {stage}\n'
        for ns,v,pid,stage in [(10,0,1,1),(11,9,1,15),(12,0,2,2),(13,0,2,14),(14,0,2,3)])
    f.write_text(src)
    assert analyze(p)['peer_seen']==1
    for a,b in [('14 1','120 1'),('2 14','3 14'),('11 1 2 9','11 1 2 0'),('1 5 ','1 6 '),('5 0','5 1')]:
        f.write_text(src.replace(a,b))
        try:
            analyze(p)
        except ValueError:
            continue
        raise AssertionError(a)
    f.write_text(src)
    (p/'objects.status').write_text('ok')
    objects=p/'objects.log'
    objects.write_text('9 1 5 vb2 rga\n')
    assert analyze(p)['kernel_objects']==1
    for wrong in ['9 2 5 vb2 rga\n','8 1 5 vb2 rga\n','9 1 5 vb2 rga\n'*2]:
        objects.write_text(wrong)
        try:
            analyze(p)
        except ValueError:
            continue
        raise AssertionError(wrong)
