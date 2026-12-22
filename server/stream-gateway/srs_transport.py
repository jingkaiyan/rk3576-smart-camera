"""Project media API implemented by SRS with per-reader on-demand sources."""
import asyncio
import time
from datetime import datetime
import json
import os
from pathlib import Path
import secrets
import signal
import sys
from urllib.parse import urlsplit
import httpx

class SrsTransport(httpx.AsyncBaseTransport):
    def __init__(self, private):
        self.private = private
        self.config = json.loads((private / "srs.json").read_text())
        if self.config.get("main_codec") != "hevc" or self.config.get("ingest") != "srt":
            raise ValueError("Expected SRT HEVC")
        self.main_height = self.config.get("main_height", 2160)
        if self.main_height not in (1080,2160):
            raise ValueError("invalid camera profile")
        self.keys = {}
        self.http = httpx.AsyncClient(timeout=10, trust_env=False)
        self.sessions = {}
        self.workers = {}
        self.recording = None
        self.lock = asyncio.Lock()
        self.on_demand = self.config.get("on_demand", False)
        self.http_viewers = 0
        self.renewal = None
        self.legacy = set()
        self.direct = None
        self.retry_after = 0
        self.limit = 2
        self.init_routes()
        os.environ["K7_SRT_LIBRARY"]=self.config["srt_library"]
        from srt_reverse import Reverse
        self.link=Reverse(self.config["control_token"])



    def needs_uplink(self):
        return bool(self.sessions) or (self.recording is not None and self.recording.returncode is None)

    async def renew(self, *, protect=False):
        recording = self.recording is not None and self.recording.returncode is None
        owners = len(self.sessions) + self.http_viewers
        shared = protect or recording or owners > 1
        endpoint = "/publish-shared" if shared else "/publish-lease"
        aux=next((d.split("-")[1] for d in self.sessions.values() if "-" in d),"")
        await self.link.request(endpoint[1:],aux)

    async def keep_alive(self):
        while True:
            await asyncio.sleep(3)
            if not self.needs_uplink():
                try:
                    await self.link.request("ping")
                except httpx.HTTPError:
                    pass
            if self.needs_uplink():
                try:
                    await self.reconcile()
                except (RuntimeError,OSError,httpx.HTTPError):
                    continue  # Retry within the 12 second board lease.

    async def ensure_main(self, *, protect=False):
        if not self.on_demand:
            return
        await self.renew(protect=protect)
        if self.renewal is None:
            self.renewal = asyncio.create_task(self.keep_alive())
        for _ in range(40):
            if any(p["name"] == "live/camera" and p["ready"] for p in await self.paths()):
                return
            await asyncio.sleep(.1)
        raise httpx.ReadTimeout("Camera publisher did not start")


    async def aclose(self):
        srt_close = __import__("srt_io").srt.srt_close
        srt_close(self.link.fd)
        if self.renewal:
            self.renewal.cancel()
            await asyncio.gather(self.renewal, return_exceptions=True)
        for process in list(self.workers.values()) + ([self.recording] if self.recording else []):
            await self.stop(process)
        await self.http.aclose()

    async def stop(self, process):
        # Only file writers need EOS to finalize a container. Live relays are
        # stateless child processes. Avoid the BSP SRT plugin teardown crash.
        requested = signal.SIGINT if process is self.recording else signal.SIGTERM
        if process.returncode is None:
            process.send_signal(requested)
            try:
                await asyncio.wait_for(process.wait(), 10)
            except asyncio.TimeoutError:
                process.kill()
                await process.wait()
        if process.returncode not in (0, -requested):
            raise RuntimeError(f"media worker exit status {process.returncode}")

    async def start_worker(self, *args):
        log = (self.private / "srs-workers.log").open("ab")
        try:
            return await asyncio.create_subprocess_exec(
                "/usr/bin/python3", str(Path(__file__).with_name("srs_worker.py")), *args,
                stdout=log, stderr=log, env={**os.environ, "K7_VIEW_SECRET":self.keys.get(args[0],""), "K7_SRT_LIBRARY":self.config["srt_library"]})
        finally:
            log.close()

    async def paths(self):
        response = await self.http.get("http://127.0.0.1:11985/api/v1/streams/")
        response.raise_for_status()
        streams = response.json()["streams"]
        active = {s["name"]: s for s in streams if s.get("publish", {}).get("active")}
        return [{"name": "live/" + name, "ready": name in active,
                 "bytesReceived": active.get(name, {}).get("recv_bytes", 0)}
                for name in ("camera", "camera-1080", "camera-720")]

    async def board(self, path, key=None):
        ticket,when,value=self.feedback
        if path=="direct-2160" and key and len(self.sessions)==1 and ticket in self.sessions and time.monotonic()-when<2.8:
            key+=value
        data=await self.link.request(path,key or "")
        if not key:
            return True
        reply=json.loads(data)
        if reply.get("lan"):
            self.local_ip=reply["lan"]
        if reply["ready"]:
            self.observe_board(reply)
        return reply["ready"]

    def observe_board(self, reply):
        # Only deny fanout. A single direct viewer does not benefit from
        # adding a second network hop when the source is under pressure.
        now=time.monotonic()
        load=max(reply.get("cpu",-1),reply.get("ddr",-1))
        self.hot=self.hot+1 if load>=90 else 0
        if self.hot>=2 or reply.get("pressure",0)>=3:
            self.single_until=now+30
        rate=reply.get("kbps",0)
        if rate>0:
            self.recent_cost=(now,rate)


    def note_receiver(self,ticket,value):
        import re
        if len(self.sessions)==1 and self.sessions.get(ticket)=="camera" and re.fullmatch(r"[012]a[0-9]{1,6}a[0-9]{1,6}",value):
            self.feedback=(ticket,time.monotonic(),value)

    def init_routes(self):
        self.feedback=(None,0,"")
        self.single_until=self.hot=0
        self.recent_cost=(0,0)
        self.generation = 0
        self.exclusive = None
        self.suspended = None
        self.committed = {}
        self.record_lock = asyncio.Lock()
        self.io = asyncio.Lock()
        self.local_ip = self.config["board"]
        self.budget = int(self.config.get("direct_budget_kbps", 65000))
        self.costs = {"camera": int(self.config.get("main_kbps", 24000)),
                      "camera-1080":4500, "camera-720":1200}
        if self.budget < 0 or min(self.costs.values()) <= 0:
            raise ValueError("invalid uplink profile")

    def affordable(self):
        # Reserve 160 kb/s per audio track and 20% for transport and retries.
        now=time.monotonic()
        if len(self.sessions)>1 and now<self.single_until:
            return False
        stamp,rate=self.recent_cost
        cost=sum(max(self.costs[d],rate if self.direct and self.direct[0]==d and now-stamp<6 else 0)
                 +160 for d in self.sessions.values())
        return cost*6 <= self.budget*5

    def info(self, ticket):
        if ticket not in self.sessions:
            raise KeyError(ticket)
        return self.committed[ticket].copy()

    def _describe(self, ticket):
        device = self.sessions[ticket]
        height = {"camera":2160,"camera-1080":1080,"camera-720":720}[device]
        # 2160 is the original device protocol selector for the primary encoder.
        actual = self.main_height if device == "camera" else height
        result = dict(id=ticket, height=actual, target_fps=60 if device=="camera" else 30, generation=self.generation, host=self.config["srt_host"])
        if self.direct:
            return dict(result, route="direct", direct_host=self.local_ip,
                        port=18983, key=self.direct[1])
        return dict(result, route="srs", direct_host=self.config.get("direct_host",""),
                    port={2160:34610,1080:34611,720:34612}[height], key=self.keys[device])

    async def reconcile(self):
        # Physical lease and process transitions have one writer. Other tasks
        # can admit, withdraw and read a committed ticket during slow I/O.
        async with self.io:
            while True:
                generation = self.generation
                await self._transition(generation)
                if generation == self.generation:
                    if self.direct is None or len(self.sessions)!=1:
                        self.exclusive=None
                    elif self.direct!=getattr(self,"previous_direct",None):
                        self.exclusive=next(iter(self.sessions))
                    self.previous_direct=self.direct
                    self.committed = {t:self._describe(t) for t in self.sessions}
                    return

    async def _transition(self, generation):
        devices = set(self.sessions.values())
        recording = self.recording is not None and self.recording.returncode is None
        if self.needs_uplink() and self.renewal is None:
            self.renewal = asyncio.create_task(self.keep_alive())
        eligible = (len(devices)==1 and len(self.sessions)<=self.limit and self.affordable() and
                    not (self.legacy or recording or self.http_viewers) and
                    time.monotonic() >= self.retry_after and self.on_demand)
        if eligible:
            device = next(iter(devices))
            height = device.partition("-")[2] or "2160"
            key = self.direct[1] if self.direct and self.direct[0]==device else secrets.token_hex(24)
            try:
                for _ in range(24):
                    if generation != self.generation:
                        return
                    if await self.board("direct-"+height,key):
                        self.direct = (device,key)
                        eligible=self.affordable()
                        break
                    await asyncio.sleep(.15)
                else:
                    raise RuntimeError("direct not ready")
            except httpx.HTTPError:
                # An unavailable reverse channel also prevents SRS control.
                # Leave the committed direct epoch intact for an offline viewer.
                raise
            except RuntimeError:
                eligible = False
                self.retry_after = time.monotonic()+45
        if not eligible:
            if self.needs_uplink():
                if self.direct or not devices.issubset(self.workers):
                    await self.ensure_main(protect=True)
                else:
                    await self.renew()
            elif self.direct:
                try:
                    await self.board("direct-stop")
                except httpx.HTTPError:
                    pass  # Board lease expires independently.
            self.direct = None
        if generation != self.generation:
            return
        required = set() if self.direct else devices
        for device in set(self.workers)-required:
            proc = self.workers.pop(device)
            self.keys.pop(device,None)
            if proc.returncode is None:
                await self.stop(proc)
        for device in required:
            proc = self.workers.get(device)
            if proc is None or proc.returncode is not None:
                self.keys[device]=secrets.token_urlsafe(24)
                proc=self.workers[device]=await self.start_worker(device)
                await asyncio.sleep(.4)
                if proc.returncode is not None:
                    raise RuntimeError("SRT relay failed")

    async def subscribe(self, height, dynamic=False, *, resume=None):
        device = {2160:"camera",1080:"camera-1080",720:"camera-720"}[height]
        if self.main_height == 1080 and height == 1080:
            device = "camera"
        async with self.lock:
            if device != "camera" and any(d not in ("camera",device) for d in self.sessions.values()):
                raise ValueError("auxiliary channel in use")
            if resume and self.sessions.get(resume)==device and self.exclusive==resume and dynamic:
                return self.info(resume)
            if resume and dynamic and self.suspended and not self.sessions:
                until,previous,route=self.suspended
                if previous==resume and route[0]==device and time.monotonic()<until:
                    self.direct=route
            self.suspended=None
            ticket=secrets.token_urlsafe(18)
            self.sessions[ticket]=device
            if not dynamic:
                self.legacy.add(ticket)
            self.generation+=1
        try:
            await self.reconcile()
            return self.info(ticket)
        except BaseException:
            await self.release(ticket)
            raise

    async def refresh(self,ticket,relay):
        async with self.lock:
            if ticket not in self.sessions:
                raise KeyError(ticket)
            if not relay or not self.direct:
                return self.info(ticket)
            self.retry_after=time.monotonic()+45
            self.generation+=1
        await self.reconcile()
        return self.info(ticket)

    async def release(self,key,*,expired=False):
        async with self.lock:
            if not self.sessions.pop(key,None):
                return
            if expired and not self.sessions and self.exclusive==key and self.direct:
                self.suspended=(time.monotonic()+90,key,self.direct)
            self.committed.pop(key,None)
            self.legacy.discard(key)
            self.generation+=1
            if not self.sessions:
                self.retry_after=0
            elif not self.direct:
                self.retry_after=max(self.retry_after,time.monotonic()+8)
        await self.reconcile()

    async def handle_async_request(self, request):
        path = request.url.path
        try:
            if request.url.port == 19998:
                if path == "/v3/paths/list":
                    if request.url.params.get("purpose") == "record":
                        async with self.record_lock:
                            self.generation+=1
                            self.retry_after=time.monotonic()+15
                            await self.reconcile()
                            await self.ensure_main(protect=True)
                    return httpx.Response(200, json={"items": await self.paths()})
                if path.endswith("/live/camera"):
                    if request.method == "GET":
                        return httpx.Response(200, json={"record": self.recording is not None and self.recording.returncode is None})
                    value = json.loads(request.content)
                    async with self.record_lock:
                        if value.get("record"):
                            if self.recording and self.recording.returncode is None:
                                return httpx.Response(409)
                            self.retry_after=time.monotonic()+15
                            self.generation+=1
                            await self.reconcile()
                            await self.ensure_main(protect=True)
                            folder = Path(self.config["root"]) / "recordings/live/camera"
                            folder.mkdir(parents=True, exist_ok=True)
                            filename = folder / (datetime.now().strftime("%Y%m%d-%H%M%S-%f") + ".mp4")
                            self.recording = await self.start_worker("record", str(filename))
                            await asyncio.sleep(1)
                            if self.recording.returncode is not None:
                                return httpx.Response(503)
                        elif self.recording:
                            await self.stop(self.recording)
                            self.recording = None
                            self.generation+=1
                    return httpx.Response(200, json={})
            return httpx.Response(404)
        except (httpx.HTTPError, OSError, ValueError, RuntimeError):
            return httpx.Response(503)

