"""Same-origin viewing gateway; encoding and capture stay on the K7."""
import asyncio
import base64
from contextlib import asynccontextmanager
import hashlib
import hmac
import json
import logging
from http.cookiejar import CookieJar, DefaultCookiePolicy
import math
import os
from pathlib import Path
import re
import secrets
import time
import weakref
from urllib.parse import urlsplit
from fastapi import FastAPI, HTTPException, Request
from fastapi.responses import FileResponse, JSONResponse, Response, StreamingResponse, RedirectResponse
import httpx
import sys
sys.path.insert(0, str(Path(__file__).parent))

from recording_api import attach_recording_routes
from starlette.background import BackgroundTask

ROOT = Path(__file__).resolve().parents[2]
COOKIE = "k7_view"
SESSION_SECONDS = 1800

class NoMediaCookies(DefaultCookiePolicy):
    """Every upstream request uses Basic auth; reader state stays in its explicit URL."""
    def set_ok(self, cookie, request):
        return False

    def return_ok(self, cookie, request):
        return False


def password_hash(password, salt):
    return hashlib.scrypt(password.encode(), salt=bytes.fromhex(salt), n=16384, r=8, p=1).hex()

def local_grant(key):
    grant=f"{int(time.time())+min(900,SESSION_SECONDS)}.{secrets.token_hex(16)}"
    mac=hmac.digest(key.encode(),("k7-local-v1:"+grant).encode(),"sha256")
    return grant+"."+mac.hex()


def create_app(directory=None, transport=None, clock=time.monotonic):
    private = Path(directory or ROOT / "config/private/stream-gateway")
    access = json.loads((private / "watch-access.json").read_text())
    media = json.loads((private / "credentials.json").read_text())
    sessions, readers, failures = {}, {}, {}
    leases = {}
    has_board = (private / "srs.json").exists()
    if transport is None and (private / "srs.json").exists():
        from srs_transport import SrsTransport
        transport = SrsTransport(private)
    demand = getattr(transport, "on_demand", False)
    running = {}
    viewers = {}
    client = httpx.AsyncClient(transport=transport, cookies=CookieJar(policy=NoMediaCookies()), timeout=httpx.Timeout(10, connect=3),
        limits=httpx.Limits(max_connections=32, max_keepalive_connections=8),
        auth=("viewer", media["viewer"]), follow_redirects=False)

    expired_owner={}
    media_locks=weakref.WeakValueDictionary()
    def media_lock(token):
        return media_locks.setdefault(token,asyncio.Lock())

    async def release_unlocked(token, key=None, *, expired=False):
        for ident, owner in list(readers.items()):
            if token==owner and (key is None or ident==key):
                readers.pop(ident,None)
                try:
                    if expired and hasattr(transport,"exclusive"):
                        expired_owner[token]=(ident,clock()+90)
                        await transport.release(ident,expired=True)
                    else:
                        await transport.release(ident)
                except (RuntimeError,OSError,httpx.HTTPError):
                    logging.warning("media release incomplete")
        if token not in readers.values():
            leases.pop(token,None)

    async def release_media(token):
        async with media_lock(token):
            await release_unlocked(token)

    async def revoke(token):
        sessions.pop(token, None)
        expired_owner.pop(token,None)
        await release_media(token)

    async def expire_media():
        for token, deadline in list(leases.items()):
            if deadline <= clock():
                async with media_lock(token):
                    if leases.get(token,0)<=clock():
                        await release_unlocked(token,expired=True)

    async def reap():
        while True:
            await asyncio.sleep(5)
            await expire_media()
            for token in set(readers.values()) | set(sessions):
                if sessions.get(token, 0) <= clock():
                    await revoke(token)

    @asynccontextmanager
    async def lifespan(app):
        signal_server = None
        if (private/"gateway.pem").exists():
            import ssl
            import uvicorn
            from uvicorn.protocols.http.h11_impl import H11Protocol
            ctx=ssl.create_default_context(ssl.Purpose.CLIENT_AUTH)
            ctx.load_cert_chain(private/"gateway.pem",private/"gateway.key")
            ctx.load_verify_locations(cafile=str(private/"camera.pem"))
            ctx.verify_mode=ssl.CERT_REQUIRED
            cfg=uvicorn.Config(app,access_log=False,lifespan="off",proxy_headers=False)
            cfg.load()
            state=uvicorn.Server(cfg).server_state
            signal_server=await asyncio.get_running_loop().create_server(
                lambda: H11Protocol(config=cfg,server_state=state,app_state={}),
                "10.16.48.202",38877,ssl=ctx,ssl_handshake_timeout=4)
            transport.renewal=asyncio.create_task(transport.keep_alive())
        task = asyncio.create_task(reap())
        recording_watch = asyncio.create_task(recordings.watch())
        yield
        if signal_server:
            signal_server.close()
            await signal_server.wait_closed()
        recording_watch.cancel()
        try:
            await recording_watch
        except asyncio.CancelledError:
            pass
        task.cancel()
        try:
            await task
        except asyncio.CancelledError:
            pass
        for token in list(sessions):
            await revoke(token)
        await client.aclose()

    app = FastAPI(lifespan=lifespan, docs_url=None, redoc_url=None, openapi_url=None)

    def viewer(request):
        token = request.cookies.get(COOKIE, "")
        if sessions.get(token, 0) <= clock():
            raise HTTPException(401, "观看授权已过期，请重新登录")
        return token

    def same_origin(request):
        origin = request.headers.get("origin")
        if origin and urlsplit(origin).netloc != request.headers.get("host"):
            raise HTTPException(403, "不允许跨站操作")

    recordings = attach_recording_routes(app, ROOT if transport is None or (private / "srs.json").exists() else private, private, client, viewer, same_origin)

    @app.middleware("http")
    async def headers(request, next_handler):
        # The board handles /k7-local on the first request of a connection.
        # Never leave a reusable upstream socket after login/bootstrap.
        if request.url.path.startswith("/k7-local/"):
            return JSONResponse({"detail":"reconnect locally"},421,
                                headers={"Connection":"close","Cache-Control":"no-store"})
        response = await next_handler(request)
        if has_board and request.url.path in ("/api/login","/api/status"):
            response.headers["Connection"]="close"
        response.headers.update({
            "Cache-Control": "no-store", "X-Content-Type-Options": "nosniff",
            "Referrer-Policy": "no-referrer",
            "Content-Security-Policy": "default-src 'self'; script-src 'self'; style-src 'self'; connect-src 'self'; media-src 'self' blob:; worker-src 'self' blob:; frame-ancestors 'none'; base-uri 'none'; form-action 'self'"})
        return response

    @app.get("/")
    async def home():
        return RedirectResponse("/downloads/rk3576-camera.apk")

    @app.get("/downloads/rk3576-camera.apk")
    async def android_app(request: Request):
        package = ROOT / "releases/android/RK3576-Camera-debug.apk"
        if not package.is_file():
            raise HTTPException(404, "Android 客户端尚未发布")
        return FileResponse(package, media_type="application/vnd.android.package-archive",
                            filename="RK3576-Camera.apk", headers={"Cache-Control": "no-store"})

    @app.post("/api/login")
    async def login(request: Request):
        same_origin(request)
        if request.headers.get("content-type", "").split(";")[0] != "application/json":
            raise HTTPException(415)
        if int(request.headers.get("content-length", "0")) > 4096:
            raise HTTPException(413)
        address, now = request.client.host, clock()
        for ip, (_, deadline) in list(failures.items()):
            if deadline <= now:
                failures.pop(ip)
        if failures.get(address, (0, 0))[0] >= 8:
            raise HTTPException(429, "尝试过多，请稍后再试")
        body = await request.body()
        if len(body) > 4096:
            raise HTTPException(413)
        try:
            form = json.loads(body)
        except ValueError:
            raise HTTPException(400)
        if not isinstance(form, dict):
            raise HTTPException(400)
        username, password = form.get("username"), form.get("password")
        if not isinstance(username, str) or not isinstance(password, str) or len(password) > 256:
            raise HTTPException(400)
        actual = await asyncio.to_thread(password_hash, password, access["salt"])
        if username != access["username"] or not hmac.compare_digest(actual, access["password_hash"]):
            if len(failures) < 2048 or address in failures:
                failures[address] = (failures.get(address, (0, 0))[0] + 1, now + 60)
            raise HTTPException(401, "账号或密码错误")
        failures.pop(address, None)
        if request.cookies.get(COOKIE):
            await revoke(request.cookies[COOKIE])
        if len(sessions) >= 32:
            raise HTTPException(503, "观看连接已满")
        token = secrets.token_urlsafe(32)
        sessions[token] = clock() + SESSION_SECONDS
        payload={"device":access["device"], "expires_in":SESSION_SECONDS}
        if has_board and isinstance(getattr(transport,"config",None),dict):
            key=transport.config.get("control_token")
            if key:
                payload["local_grant"]=local_grant(key)
        response = JSONResponse(payload,headers={"Cache-Control":"no-store"})
        response.set_cookie(COOKIE, token, max_age=SESSION_SECONDS, httponly=True,
                            secure=request.url.scheme == "https", samesite="strict")
        return response

    @app.post("/api/logout")
    async def logout(request: Request):
        same_origin(request)
        await revoke(request.cookies.get(COOKIE, ""))
        response = JSONResponse({"logged_out": True})
        response.delete_cookie(COOKIE)
        return response

    @app.post("/api/srt/open/{height}")
    async def subscribe(height:int, request:Request):
        same_origin(request)
        token=viewer(request)
        if height not in (2160,1080,720):
            raise HTTPException(400)
        async with media_lock(token):
            dynamic=request.query_params.get("v")=="2"
            ident=request.headers.get("x-k7-ticket","")
            old,until=expired_owner.pop(token,("",0))
            # Activity recreation can lose the ticket while the authenticated
            # owner and offline lease survive. Never borrow another owner.
            if dynamic and not ident and hasattr(transport,"exclusive"):
                current=transport.exclusive
                if current and readers.get(current)==token:
                    ident=current
                elif not any(owner==token for owner in readers.values()):
                    ident=old
            resume=None
            if dynamic and ident and hasattr(transport,"exclusive"):
                if readers.get(ident)==token and transport.exclusive==ident and transport.info(ident)["height"]==height:
                    leases[token]=clock()+24
                    return transport.info(ident)
                if old==ident and clock()<until:
                    resume=ident
            await release_unlocked(token)
            try:
                if resume:
                    data=await transport.subscribe(height,True,resume=resume)
                else:
                    data=await transport.subscribe(height,dynamic)
            except ValueError:
                raise HTTPException(423,"其他用户正在使用另一辅档")
            except (RuntimeError,OSError,httpx.HTTPError):
                raise HTTPException(503,"SRT 上行未就绪")
            if sessions.get(token,0)<=clock():
                await transport.release(data["id"])
                raise HTTPException(401)
            readers[data["id"]]=token
            leases[token]=clock()+24
            return data

    @app.post("/api/srt/{action}/{key}")
    async def keep(action:str,key:str,request:Request):
        same_origin(request)
        token=viewer(request)
        async with media_lock(token):
            if readers.get(key)!=token:
                raise HTTPException(404)
            if action=="close":
                await release_unlocked(token,key)
            elif action in ("keep","relay"):
                leases[token]=clock()+24
                try:
                    if hasattr(transport,"note_receiver"):
                        transport.note_receiver(key,request.headers.get("x-k7-feedback",""))
                    return await transport.refresh(key,action=="relay")
                except (KeyError,RuntimeError,OSError,httpx.HTTPError):
                    raise HTTPException(503)
            else:
                raise HTTPException(404)
        return {"ok":True}

    # A single latest value is shared across viewers. No per-client backlog.
    people_lock = asyncio.Lock()
    latest_people = None
    people_at = float("-inf")

    async def sample_people():
        nonlocal latest_people, people_at
        async with people_lock:
            if clock() - people_at >= .055:
                try:
                    packet = json.loads(await transport.link.request("people"))
                    latest_people = {key: packet[key] for key in ("active","ready","people","frame")}
                except (httpx.HTTPError, KeyError, ValueError):
                    latest_people = {"active": False, "ready": False, "people": [], "frame": -1}
                people_at = clock()
            return latest_people

    @app.get("/api/people")
    async def people(request: Request):
        token = viewer(request)
        if not has_board:
            raise HTTPException(404)
        if token not in readers.values():
            raise HTTPException(409)

        async def latest():
            while sessions.get(token, 0) > clock() and token in readers.values():
                data = await sample_people()
                yield json.dumps(data, separators=(",", ":")) + "\n"
                await asyncio.sleep(.066)

        return StreamingResponse(latest(), media_type="application/x-ndjson",
            headers={"Cache-Control": "no-store, no-transform", "X-Accel-Buffering": "no"})

    @app.get("/api/status")
    async def status(request: Request):
        token = viewer(request)
        try:
            result = await client.get("http://127.0.0.1:19998/v3/paths/list", auth=None)
            result.raise_for_status()
            paths = result.json()["items"]
            available = {p["name"] for p in paths}
            path = next((p for p in paths if p["name"] == "live/" + access["device"]), {})
        except (httpx.HTTPError, ValueError, KeyError):
            if not has_board:
                return JSONResponse({"state": "gateway_unavailable"}, status_code=503)
            available, path = {"live/" + access["device"]}, {}
        return {"state":"live" if path.get("ready") else "publisher_offline",
                "device":access["device"], "transport":"srt", "codec":"hevc",
                "profiles":[h for h in (720,1080,2160) if h<=getattr(transport,"main_height",2160)]}
    return app

def provision(directory):
    directory.mkdir(parents=True, exist_ok=True, mode=0o700)
    target = directory / "watch-access.json"
    if target.exists():
        return
    password, salt = secrets.token_urlsafe(18), secrets.token_hex(16)
    config = {"username": "field-viewer", "salt": salt,
              "password_hash": password_hash(password, salt), "device": "camera"}
    for path, value in [(target, json.dumps(config)), (directory / "watch-login.txt",
                        "username=field-viewer\npassword=" + password + "\n")]:
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as output:
            output.write(value)

if __name__ == "__main__":
    import uvicorn
    private = ROOT / "config/private/stream-gateway"
    provision(private)
    # Optional lab profile. Do not require a system-wide service installation.
    launcher = ROOT.parent / "c2/start_private.py"
    if launcher.is_file() and not (private/"gateway.pem").exists():
        import subprocess
        subprocess.run([sys.executable, str(launcher)], check=False)
    uvicorn.run(create_app(private), host="127.0.0.1", port=8877, access_log=False,
                proxy_headers=True, forwarded_allow_ips="127.0.0.1")
