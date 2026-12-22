#!/usr/bin/env python3
"""Real Unix socket tests against the C++ epoll service and Gst test sources."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest

PARSER = argparse.ArgumentParser()
PARSER.add_argument("--server", required=True)
PARSER.add_argument("--client", required=True)
ARGS, UNIT_ARGS = PARSER.parse_known_args()
LOADER = importlib.util.spec_from_file_location("control_client", ARGS.client)
CLIENT = importlib.util.module_from_spec(LOADER)
LOADER.loader.exec_module(CLIENT)


def message(kind="status", request="q", caller="test", **extra):
    return dict(schema_version=1, request_id=request, caller_instance_id=caller,
                command_type=kind, **extra)


def frame(obj):
    data = json.dumps(obj, separators=(",", ":")).encode()
    return struct.pack("!I", len(data)) + data


def exact(connection, length):
    result = bytearray()
    deadline = time.monotonic() + 3
    while len(result) < length:
        connection.settimeout(max(.001, deadline - time.monotonic()))
        data = connection.recv(length - len(result))
        if not data:
            raise EOFError("truncated response")
        result.extend(data)
    return result


def response(connection):
    size, = struct.unpack("!I", exact(connection, 4))
    if not 0 < size <= 4096:
        raise AssertionError("response size")
    return json.loads(exact(connection, size))


class Service:
    def __init__(self, capacity=64, timeout=350, chunk=16384):
        self.directory = tempfile.TemporaryDirectory(prefix="rk-ipc-")
        self.path = str(Path(self.directory.name) / "control.sock")
        self.process = subprocess.Popen([ARGS.server, "--socket", self.path,
                                         "--command-capacity", str(capacity),
                                         "--io-timeout-ms", str(timeout),
                                         "--write-chunk-bytes", str(chunk)],
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                        text=True)
        ready, _, _ = select.select([self.process.stdout], [], [], 5)
        if not ready or self.process.stdout.readline().strip() != '{"ready":true,"backend":"host_synthetic_only"}':
            self.close()
            raise AssertionError("service startup failed")
        self.initial_fd_count = len(os.listdir(f"/proc/{self.process.pid}/fd"))

    def connect(self):
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.settimeout(3)
        connection.connect(self.path)
        return connection

    def rpc(self, obj):
        return CLIENT.exchange(self.path, obj)

    def close(self):
        if self.process.poll() is None:
            self.process.send_signal(signal.SIGTERM)
        try:
            out, error = self.process.communicate(timeout=5)
            socket_left = Path(self.path).exists()
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.communicate()
            raise AssertionError("service did not stop")
        finally:
            self.directory.cleanup()
        if self.process.returncode != 0 or error:
            raise AssertionError(f"service exit {self.process.returncode}: {error}")
        self.final = json.loads(out.strip().splitlines()[-1])
        if socket_left:
            raise AssertionError("socket not removed")


class ProtocolIntegration(unittest.TestCase):
    def setUp(self):
        self.service = Service()

    def tearDown(self):
        if self.service:
            self.service.close()

    def start_task(self, request="start", ttl=5000, video=90, audio=150):
        return self.service.rpc(message("start", request, ttl_ms=ttl,
                                        arguments={"video_buffers": video, "audio_buffers": audio}))

    def query(self, task, caller="test"):
        return self.service.rpc(message("get", caller=caller,
                                        task_id=task["task_id"], runtime_epoch=task["runtime_epoch"]))

    def wait_state(self, task, wanted):
        end = time.monotonic() + 4
        while time.monotonic() < end:
            result = self.query(task)
            if result.get("state") == wanted:
                return result
            time.sleep(.01)
        self.fail(f"did not reach {wanted}: {result}")

    def test_split_coalesced_and_half_close(self):
        with self.service.connect() as c:
            data = frame(message())
            for byte in data[:4]:
                c.sendall(bytes([byte])); time.sleep(.005)
            c.sendall(data[4:20]); c.sendall(data[20:])
            self.assertTrue(response(c)["ok"])
            c.sendall(frame(message(request="a")) + frame(message(request="b")))
            c.shutdown(socket.SHUT_WR)
            replies = [response(c), response(c)]
            self.assertEqual({r["request_id"] for r in replies}, {"a", "b"})
            self.assertEqual(c.recv(1), b"")

    def test_mutation_query_cancel_identity_and_replay(self):
        config = self.service.rpc(message("configure", "config", ttl_ms=5000,
            expected_configuration_revision=0, arguments={"video_buffers": 6, "audio_buffers": 10}))
        self.assertEqual(config["configuration_revision"], 1)
        stale = self.service.rpc(message("configure", "stale", ttl_ms=5000,
            expected_configuration_revision=0, arguments={"video_buffers": 6, "audio_buffers": 10}))
        self.assertEqual(stale["error"], "StaleRevision")
        task = self.start_task()
        self.assertTrue(task["ok"])
        self.assertEqual(self.query(task, caller="another")["error"], "NotFound")
        self.assertEqual(self.start_task("other")["error"], "Busy")
        replay = self.start_task()
        self.assertTrue(replay["replay"])
        self.assertEqual(replay["task_id"], task["task_id"])
        self.assertEqual(self.start_task(video=91)["error"], "Conflict")
        self.wait_state(task, "Running")
        self.assertEqual(self.service.rpc(message("cancel", "cancel", task_id=task["task_id"],
            runtime_epoch="00000000-0000-0000-0000-000000000000"))["error"], "StaleEpoch")
        cancelled = self.service.rpc(message("cancel", "cancel", task_id=task["task_id"],
            runtime_epoch=task["runtime_epoch"]))
        self.assertEqual(cancelled["state"], "Cancelling")
        self.wait_state(task, "Cancelled")
        self.assertEqual(self.service.rpc(message("cancel", "again", task_id=task["task_id"],
            runtime_epoch=task["runtime_epoch"]))["error"], "AlreadyFinal")
        next_task = self.start_task("finite", video=6, audio=10)
        self.wait_state(next_task, "Completed")

    def test_deadline_and_disconnected_start_retry(self):
        task = self.start_task(ttl=50)
        self.assertEqual(self.wait_state(task, "Failed")["task_error"], "Deadline")
        req = message("start", "lost-response", ttl_ms=5000,
                      arguments={"video_buffers": 90, "audio_buffers": 150})
        with self.service.connect() as c:
            c.sendall(frame(req))
            # Disconnect before reading any response; bytes already sent must not
            # turn a later retry into a second task.
        time.sleep(.05)
        retried = self.service.rpc(req)
        self.assertTrue(retried["replay"])
        task = retried
        self.service.rpc(message("cancel", "cancel", task_id=task["task_id"], runtime_epoch=task["runtime_epoch"]))
        self.wait_state(task, "Cancelled")

    def test_invalid_frames_and_json(self):
        for size in (0, 65537, 0xffffffff):
            with self.service.connect() as c:
                c.sendall(struct.pack("!I", size))
                self.assertEqual(c.recv(1), b"")
        with self.service.connect() as c:
            c.sendall(struct.pack("!I", 1) + b"{")
            self.assertEqual(response(c)["error"], "InvalidArgument")
            c.sendall(frame(message(request="after-bad-json")))
            self.assertTrue(response(c)["ok"])
        with self.service.connect() as c:
            c.sendall(struct.pack("!I", 100) + b"short")
            c.shutdown(socket.SHUT_WR)
            self.assertEqual(c.recv(1), b"")

    def test_assembly_deadline_and_connection_limit(self):
        with self.service.connect() as slow:
            slow.sendall(b"\x00")
            time.sleep(.2)
            slow.sendall(b"\x00")  # Trickle does not renew the first-byte deadline.
            time.sleep(.25)
            self.assertEqual(slow.recv(1), b"")
        connections = [self.service.connect() for _ in range(8)]
        try:
            for c in connections:
                c.sendall(frame(message()))
                self.assertTrue(response(c)["ok"])
            with self.service.connect() as extra:
                self.assertEqual(extra.recv(1), b"")
        finally:
            for c in connections:
                c.close()

    def test_client_cli_and_fd_recovery(self):
        result = subprocess.run([sys.executable, ARGS.client, "--socket", self.service.path,
                                 "start", "--video-buffers", "6", "--audio-buffers", "10", "--wait"],
                                capture_output=True, text=True, timeout=8)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout.splitlines()[-1])["state"], "Completed")
        time.sleep(.05)
        baseline = len(os.listdir(f"/proc/{self.service.process.pid}/fd"))
        for n in range(60):
            self.assertTrue(self.service.rpc(message(request=f"fd{n}"))["ok"])
        time.sleep(.05)
        self.assertEqual(len(os.listdir(f"/proc/{self.service.process.pid}/fd")), baseline)

    def test_slow_reader_isolation(self):
        with self.service.connect() as slow:
            slow.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
            packet = frame(message())
            # Roughly 45 KiB input, replies exceed the small kernel send buffer.
            slow.sendall(packet * 350)
            time.sleep(.08)
            self.assertTrue(self.service.rpc(message(request="healthy"))["ok"])
            time.sleep(.5)
            slow.settimeout(2)
            try:
                while slow.recv(4096):
                    pass
            except ConnectionResetError:
                pass
        self.assertTrue(self.service.rpc(message(request="after-slow"))["ok"])
        self.service.close()
        self.assertGreater(self.service.final["write_timeouts"], 0)
        self.service = None


class CapacityAndLifecycle(unittest.TestCase):
    def test_fragmented_output_cursor(self):
        service = Service(chunk=7)
        try:
            with service.connect() as c:
                c.sendall(frame(message(request="fragmented-output")))
                self.assertEqual(response(c)["request_id"], "fragmented-output")
            self.assertTrue(service.rpc(message())["ok"])
        finally:
            service.close()
        self.assertGreater(service.final["fragmented_frame_sends"], 0)

    def test_bounded_command_admission(self):
        service = Service(capacity=1)
        try:
            with service.connect() as c:
                c.sendall(b"".join(frame(message(request=f"burst{n}")) for n in range(8)))
                replies = [response(c) for _ in range(8)]
                self.assertTrue(any(r.get("error") == "Busy" for r in replies))
                self.assertTrue(any(r.get("ok") for r in replies))
            self.assertTrue(service.rpc(message(request="recovered"))["ok"])
        finally:
            service.close()
        self.assertGreater(service.final["busy_replies"], 0)

    def test_shutdown_live_task_and_socket_collision(self):
        service = Service()
        path = service.path
        try:
            task = service.rpc(message("start", "long", ttl_ms=30000,
                arguments={"video_buffers": 1800, "audio_buffers": 3000}))
            self.assertTrue(task["ok"])
            duplicate = subprocess.run([ARGS.server, "--socket", path], capture_output=True, text=True, timeout=5)
            self.assertNotEqual(duplicate.returncode, 0)
            self.assertTrue(Path(path).is_socket())
            self.assertTrue(service.rpc(message())["ok"])
        finally:
            service.close()
        self.assertFalse(Path(path).exists())
        with tempfile.TemporaryDirectory(prefix="rk-ipc-file-") as folder:
            target = Path(folder) / "keep"
            target.write_text("do not delete")
            result = subprocess.run([ARGS.server, "--socket", str(target)], capture_output=True, text=True, timeout=5)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(target.read_text(), "do not delete")
        with tempfile.TemporaryDirectory(prefix="rk-ipc-perm-") as folder:
            os.chmod(folder, 0o755)
            target = Path(folder) / "control.sock"
            result = subprocess.run([ARGS.server, "--socket", str(target)], capture_output=True, text=True, timeout=5)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(target.exists())


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0], *UNIT_ARGS], verbosity=2)
