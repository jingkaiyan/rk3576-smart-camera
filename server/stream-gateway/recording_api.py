"""Authenticated manual recordings, saved by the SRT remux worker in this project's directory."""
import asyncio
import json
import os
import re
import shutil
import time
from fastapi import HTTPException, Request
from fastapi.responses import FileResponse
import httpx

class Recordings:
    def __init__(self, root, client, private):
        self.root = root
        self.client = client
        self.directory = root / "recordings/live/camera"
        self.state_file = private / "recording-state.json"
        self.state = json.loads(self.state_file.read_text()) if self.state_file.exists() else {}
        self.lock = asyncio.Lock()

    def save(self, state):
        temporary = self.state_file.with_suffix(".new")
        fd = os.open(temporary, os.O_CREAT | os.O_WRONLY | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "w") as output:
            json.dump(state, output)
        temporary.replace(self.state_file)
        self.state = state

    async def active(self):
        response = await self.client.get(
            "http://127.0.0.1:19998/v3/config/paths/get/live/camera", auth=None)
        response.raise_for_status()
        return response.json().get("record", False)

    async def patch(self, value):
        response = await self.client.patch(
            "http://127.0.0.1:19998/v3/config/paths/patch/live/camera", json=value, auth=None)
        if response.is_error:
            raise HTTPException(503, "录像服务暂不可用")

    async def start(self):
        async with self.lock:
            if await self.active():
                raise HTTPException(409, "服务器正在录像")
            paths = await self.client.get("http://127.0.0.1:19998/v3/paths/list?purpose=record", auth=None)
            paths.raise_for_status()
            if not any(p["name"] == "live/camera" and p.get("ready") for p in paths.json()["items"]):
                raise HTTPException(409, "摄像头尚未上线")
            if shutil.disk_usage(self.root).free < 512 * 1024 * 1024:
                raise HTTPException(507, "服务器录像空间不足")
            self.directory.mkdir(parents=True, exist_ok=True)
            await self.patch({
                "record": True,
                "recordPath": str(self.root / "recordings/%path/%Y%m%d-%H%M%S-%f"),
                "recordFormat": "fmp4",
                "recordPartDuration": "100ms",
                "recordSegmentDuration": "10m",
                "recordDeleteAfter": "0s",
            })
            now = time.time()
            try:
                self.save({"started_at": now, "deadline": now + 600})
            except OSError:
                await self.patch({"record": False})
                raise
            return {"active": True, **self.state}

    async def stop(self, expected_deadline=None):
        async with self.lock:
            if expected_deadline is not None and self.state.get("deadline") != expected_deadline:
                return {"active": await self.active()}
            await self.patch({"record": False})
            self.save({})
            return {"active": False}

    async def watch(self):
        while True:
            await asyncio.sleep(2)
            deadline = self.state.get("deadline", 0)
            if deadline and time.time() >= deadline:
                try:
                    await self.stop(expected_deadline=deadline)
                except (httpx.HTTPError, OSError):
                    # Keep the persisted deadline and retry when the media service returns.
                    await asyncio.sleep(3)

    def file(self, name):
        if not re.fullmatch(r"[0-9-]+\.mp4", name):
            raise HTTPException(404)
        path = self.directory / name
        if not path.is_file():
            raise HTTPException(404, "录像文件不存在")
        return path

    async def closed_file(self, name):
        path = self.file(name)
        if await self.active() and path.stat().st_mtime >= self.state.get("started_at", 0) - 2:
            raise HTTPException(409, "请先停止这段录像")
        return path

    async def listing(self):
        active = await self.active()
        files = sorted(self.directory.glob("*.mp4"), key=lambda p: p.stat().st_mtime, reverse=True)[:50]
        return {"active": active, **self.state, "items": [
            {"id": p.name, "size": p.stat().st_size,
             "created": p.name[:8] + " " + p.name[9:15],
             "recording": active and p.stat().st_mtime >= self.state.get("started_at", float("inf")) - 2}
            for p in files]}

def attach_recording_routes(app, root, private, client, viewer, same_origin):
    recordings = Recordings(root, client, private)

    @app.get("/api/recordings")
    async def listing(request: Request):
        viewer(request)
        return await recordings.listing()

    @app.post("/api/recordings/start")
    async def start(request: Request):
        same_origin(request)
        viewer(request)
        return await recordings.start()

    @app.post("/api/recordings/stop")
    async def stop(request: Request):
        same_origin(request)
        viewer(request)
        return await recordings.stop()

    @app.get("/api/recordings/{name}/file")
    async def download(name: str, request: Request):
        viewer(request)
        return FileResponse(await recordings.closed_file(name), media_type="video/mp4", filename=name)

    @app.post("/api/recordings/{name}/delete")
    async def delete(name: str, request: Request):
        same_origin(request)
        viewer(request)
        async with recordings.lock:
            path = await recordings.closed_file(name)
            path.unlink()
        return {"deleted": True}

    return recordings
