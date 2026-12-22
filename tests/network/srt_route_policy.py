"""No network or media. Run from the gateway root with its Python environment."""
import asyncio
from pathlib import Path
import sys
import time
from types import SimpleNamespace
sys.path.insert(0,str(Path.cwd()/'server/stream-gateway'))
from srs_transport import SrsTransport

class Fake(SrsTransport):
    def __init__(self):
        self.config=dict(board='camera',srt_host='tail',direct_host='server')
        self.limit=2
        self.main_height=2160
        self.init_routes()
        self.lock=asyncio.Lock()
        self.sessions,self.workers,self.keys={},{},{}
        self.direct=self.recording=None
        self.on_demand=self.renewal=True
        self.legacy=set()
        self.http_viewers=self.retry_after=0
    async def board(self,*args): return True
    async def ensure_main(self,**kw): pass
    async def renew(self,**kw): pass
    async def start_worker(self,*args): return SimpleNamespace(returncode=None)
    async def stop(self,proc): proc.returncode=0

async def fail(**kw): raise RuntimeError("offline")

async def test():
    g=Fake()
    a,b,c=[await g.subscribe(2160,True) for _ in range(3)]
    assert [i['route'] for i in [a,b,c]]==['direct','direct','srs']
    assert g.info(a['id'])['key']==g.info(c['id'])['key']
    await g.release(c['id'])
    assert g.direct is None
    g.retry_after=time.monotonic()-1
    await g.reconcile()
    assert not g.workers and g.info(a['id'])['route']=='direct'
    assert g.info(a['id'])['key']!=a['key']
    await g.release(b['id'])
    assert (await g.refresh(a['id'],True))['route']=='srs'
    await g.release(a['id'])
    assert not g.workers and not g.sessions
    a=await g.subscribe(720,True)
    b=await g.subscribe(2160,True)
    assert b['route']=='srs' and len(g.workers)==2
    try: await g.subscribe(1080,True)
    except ValueError: pass
    else: raise AssertionError('two auxiliary profiles admitted')
    g=Fake()
    assert (await g.subscribe(2160))['route']=='srs'
    g=Fake()
    g.recording=SimpleNamespace(returncode=None)
    assert (await g.subscribe(2160,True))['route']=='srs'
    g=Fake()
    g.main_height=1080
    g.budget=35000
    a=await g.subscribe(1080,True)
    assert a['target_fps']==60 and a['route']=='direct'
    b=await g.subscribe(1080,True)
    assert b['route']=='srs' and g.info(a['id'])['generation']==b['generation']
    g=Fake()
    a=await g.subscribe(720,True)
    assert a['target_fps']==30
    entered,resume=asyncio.Event(),asyncio.Event()
    async def pause(*args):
        entered.set()
        await resume.wait()
        return True
    g.board=pause
    pending=asyncio.create_task(g.subscribe(720,True))
    await asyncio.wait_for(entered.wait(),1)
    assert await asyncio.wait_for(g.refresh(a['id'],False),.1)==a
    third=asyncio.create_task(g.subscribe(720,True))
    await asyncio.sleep(0)
    assert len(g.sessions)==3
    resume.set()
    replies=await asyncio.gather(pending,third)
    assert all(r['route']=='srs' and r['generation']==3 for r in replies)
    assert g.info(a['id'])['route']=='srs'
    g=Fake()
    g.ensure_main=fail
    try:await g.subscribe(720,False)
    except RuntimeError:pass
    else:raise AssertionError("failed open")
    assert not g.sessions and not g.committed and not g.legacy
    g=Fake()
    a=await g.subscribe(720,True)
    assert g.exclusive==a['id']
    await g.release(a['id'],expired=True)
    assert not g.sessions and g.direct is None
    b=await g.subscribe(720,True,resume=a['id'])
    assert b['key']==a['key'] and b['id']!=a['id']
    await g.release(b['id'],expired=True)
    c=await g.subscribe(720,True,resume='other')
    assert c['key']!=b['key']
    d=await g.subscribe(720,True)
    await g.release(c['id'])
    await g.release(d['id'],expired=True)
    assert g.suspended is None
    e=await g.subscribe(720,True)
    await g.release(e['id'],expired=True)
    f=await g.subscribe(2160,True,resume=e['id'])
    assert f['key']!=e['key']
    await g.release(f['id'],expired=True)
    g.suspended=(0,*g.suspended[1:])
    assert (await g.subscribe(2160,True,resume=f['id']))['key']!=f['key']
    for metric in (dict(cpu=95),dict(ddr=94),dict(pressure=3),dict(kbps=31000)):
        g=Fake()
        await g.subscribe(2160,True)
        g.observe_board(metric)
        if "cpu" in metric or "ddr" in metric:
            assert not g.single_until
            g.observe_board(metric)
        assert g.affordable()
        assert (await g.subscribe(2160,True))["route"]=="srs"
    print("route policy OK")
asyncio.run(test())
