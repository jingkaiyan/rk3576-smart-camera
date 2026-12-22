"""Recording ownership, lifetime and file isolation: no real camera is used here."""
import asyncio
import time
import httpx
import pytest
from fastapi import HTTPException
from recording_api import Recordings

def manager(tmp_path):
    config = {"record": False}
    def media(request):
        if request.url.path.endswith("/paths/list"):
            return httpx.Response(200, json={"items": [{"name": "live/camera", "ready": True}]})
        if request.method == "PATCH":
            import json
            config.update(json.loads(request.content))
        return httpx.Response(200, json=config)
    client = httpx.AsyncClient(transport=httpx.MockTransport(media))
    return Recordings(tmp_path, client, tmp_path), config, client

def test_start_stop_and_persisted_deadline(tmp_path):
    async def check():
        recordings, config, client = manager(tmp_path)
        try:
            result = await recordings.start()
            assert result["active"] and config["record"]
            assert "%path" in config["recordPath"]
            assert result["deadline"] - result["started_at"] == 600
            restored = Recordings(tmp_path, client, tmp_path)
            assert restored.state == recordings.state
            with pytest.raises(HTTPException) as failure:
                await recordings.start()
            assert failure.value.status_code == 409
            await recordings.stop()
            assert not config["record"] and recordings.state == {}
        finally:
            await client.aclose()
    asyncio.run(check())

def test_old_expiry_cannot_stop_new_recording(tmp_path):
    async def check():
        recordings, config, client = manager(tmp_path)
        try:
            await recordings.start()
            await recordings.stop(expected_deadline=time.time() - 1)
            assert config["record"]
            await recordings.stop(expected_deadline=recordings.state["deadline"])
            assert not config["record"]
        finally:
            await client.aclose()
    asyncio.run(check())

def test_file_name_is_confined(tmp_path):
    recordings, _, client = manager(tmp_path)
    for name in ("../../secret", "notes.mp4", "20261208-123456.mp4/.."):
        with pytest.raises(HTTPException) as failure:
            recordings.file(name)
        assert failure.value.status_code == 404
    asyncio.run(client.aclose())

def test_active_file_is_not_readable_or_deletable(tmp_path):
    async def check():
        recordings, _, client = manager(tmp_path)
        try:
            await recordings.start()
            path = recordings.directory / "20261208-120000-123456.mp4"
            path.write_bytes(b"partial movie")
            with pytest.raises(HTTPException) as failure:
                await recordings.closed_file(path.name)
            assert failure.value.status_code == 409
            await recordings.stop()
            assert await recordings.closed_file(path.name) == path
        finally:
            await client.aclose()
    asyncio.run(check())
