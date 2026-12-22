"""Supervisor lifecycle tests with real child processes; no camera required."""
import json
import os
from pathlib import Path
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unittest


def fixture(role, directory, mode):
    root = Path(directory)
    stopping = False

    def stop(_signal, _frame):
        nonlocal stopping
        stopping = True

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)

    def record(event, **fields):
        fd = os.open(root / "events", os.O_CREAT | os.O_APPEND | os.O_WRONLY, 0o600)
        try:
            os.write(fd, (json.dumps(dict(event=event, role=role, pid=os.getpid(), **fields)) + "\n").encode())
        finally:
            os.close(fd)

    if role == "prepare":
        record("prepare")
        return 1 if mode == "fail" else 0

    if role == "capture":
        generation = time.monotonic_ns()
        old_live = []
        if (root / "events").exists():
            for line in (root / "events").read_text().splitlines():
                previous = json.loads(line)
                if previous["event"] == "start" and Path(f'/proc/{previous["pid"]}').exists():
                    old_live.append(previous["pid"])
        record("start", generation=generation, old_live=old_live)
        if mode == "exit":
            return 1
        if mode == "timeout-once" and not (root / "timed-out").exists():
            (root / "timed-out").touch()
            while not stopping:
                time.sleep(0.02)
            record("stop", generation=generation)
            return 0
        (root / "generation").write_text(str(generation))
        fd = int(os.environ["RKROBOT_DMA_READY_FD"])
        os.write(fd, struct.pack("=Q", generation))
        os.close(fd)
    else:
        assert os.environ["RKROBOT_DMA_SOCKET"] == str(root / "camera.sock")
        generation = int((root / "generation").read_text())
        record("start", generation=generation)
        if mode in ("crash-once", "worker-crash-once") and not (root / "crashed").exists():
            (root / "crashed").touch()
            if mode == "worker-crash-once":
                worker = subprocess.Popen([sys.executable, str(Path(__file__).resolve()),
                                           "--fixture", "worker", str(root), "normal"])
                deadline = time.monotonic() + 2
                while time.monotonic() < deadline:
                    if f'"pid": {worker.pid}' in (root / "events").read_text():
                        break
                    time.sleep(0.01)
            time.sleep(0.15)
            os.kill(os.getpid(), signal.SIGKILL)
        if mode == "clean-exit":
            time.sleep(0.15)
            return 0
    while not stopping:
        time.sleep(0.02)
    record("stop", generation=generation)
    return 0


class SessionTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dma-session-")
        self.root = Path(self.temporary.name)
        self.output = (self.root / "supervisor.log").open("w")
        self.process = None

    def tearDown(self):
        if self.process and self.process.poll() is None:
            self.process.terminate()
            self.process.wait(timeout=12)
        self.output.close()
        for event in self.events():
            if event["event"] == "start":
                self.assertFalse(Path(f'/proc/{event["pid"]}').exists(), "Old child was not reaped")
        self.temporary.cleanup()

    def events(self):
        path = self.root / "events"
        return [json.loads(line) for line in path.read_text().splitlines()] if path.exists() else []

    def log(self):
        return (self.root / "supervisor.log").read_text()

    def start(self, capture="normal", consumer="normal", prepare=None):
        def command(role, mode):
            return [sys.executable, str(Path(__file__).resolve()), "--fixture", role, str(self.root), mode]
        arguments = [EXECUTABLE, str(self.root / "camera.sock")]
        if prepare:
            arguments += ["--prepare"] + command("prepare", prepare)
        arguments += ["--capture"]
        arguments += command("capture", capture)
        arguments += ["--consumer"] + command("consumer", consumer)
        arguments += ["--consumer"] + command("consumer", "normal")
        self.process = subprocess.Popen(arguments, stdout=self.output, stderr=subprocess.STDOUT)

    def running(self, count, timeout=10):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.log().count("event=session_running") >= count:
                return
            if self.process.poll() is not None:
                self.fail(self.log())
            time.sleep(0.02)
        self.fail("Readiness deadline: " + self.log())

    def stop(self):
        self.process.terminate()
        self.assertEqual(self.process.wait(timeout=12), 0, self.log())

    def assert_new_pool_isolated(self):
        captures = [e for e in self.events() if e["event"] == "start" and e["role"] == "capture"]
        self.assertGreaterEqual(len(captures), 2)
        self.assertNotEqual(captures[0]["generation"], captures[1]["generation"])
        self.assertTrue(all(not e["old_live"] for e in captures), self.events())

    def test_prepare_runs_before_each_generation(self):
        self.start(consumer="crash-once", prepare="normal")
        self.running(2)
        self.stop()
        events = self.events()
        prepares = [e for e in events if e['event'] == 'prepare']
        captures = [e for e in events if e['event'] == 'start' and e['role'] == 'capture']
        self.assertEqual(len(prepares), len(captures))
        for capture in captures:
            self.assertEqual(events[events.index(capture) - 1]['event'], 'prepare')

    def test_failed_prepare_never_opens_capture(self):
        self.start(prepare="fail")
        self.assertEqual(self.process.wait(timeout=10), 1)
        self.assertFalse(any(e['event'] == 'start' for e in self.events()))

    def test_consumer_crash_retires_old_generation(self):
        self.start(consumer="crash-once")
        self.running(2)
        self.stop()
        self.assert_new_pool_isolated()

    def test_capture_crash_restarts_both_consumers(self):
        self.start()
        self.running(1)
        capture = next(e for e in self.events() if e["event"] == "start" and e["role"] == "capture")
        os.kill(capture["pid"], signal.SIGKILL)
        self.running(2)
        self.stop()
        self.assert_new_pool_isolated()

    def test_failed_consumer_workers_are_reaped(self):
        self.start(consumer="worker-crash-once")
        self.running(2)
        self.stop()
        self.assert_new_pool_isolated()
        self.assertTrue(any(e["role"] == "worker" for e in self.events()))

    def test_restart_budget_stops_permanent_failure(self):
        self.start(capture="exit")
        self.assertEqual(self.process.wait(timeout=10), 1)
        self.assertIn("event=restart_budget_exhausted", self.log())
        self.assertEqual(self.log().count("event=restart_scheduled"), 3)
        self.assertFalse(any(e["role"] == "consumer" for e in self.events()))

    def test_timeout_never_starts_consumers_for_unready_pool(self):
        self.start(capture="timeout-once")
        self.running(1, timeout=12)
        self.stop()
        self.assert_new_pool_isolated()
        captures = [e for e in self.events() if e["event"] == "start" and e["role"] == "capture"]
        consumers = [e for e in self.events() if e["event"] == "start" and e["role"] == "consumer"]
        self.assertTrue(all(e["generation"] == captures[1]["generation"] for e in consumers))

    def test_clean_consumer_exit_stops_session(self):
        self.start(consumer="clean-exit")
        self.assertEqual(self.process.wait(timeout=8), 0, self.log())
        self.assertNotIn("event=restart_scheduled", self.log())
        stops = [e["role"] for e in self.events() if e["event"] == "stop"]
        self.assertEqual(stops[-1], "capture", self.events())


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--fixture":
        sys.exit(fixture(*sys.argv[2:]))
    EXECUTABLE = sys.argv.pop(1)
    unittest.main()
