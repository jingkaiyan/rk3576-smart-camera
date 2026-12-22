#!/usr/bin/env python3
"""Loopback-only fault tests. Uses an isolated SRT plugin profile."""
import argparse
import contextlib
import importlib.util
import json
import os
from pathlib import Path
import select
import subprocess
import tempfile
import time
import unittest

parser = argparse.ArgumentParser()
parser.add_argument('--project', required=True)
parser.add_argument('--build', type=Path)
args, remaining = parser.parse_known_args()
project = Path(args.project).resolve()
build = args.build.resolve() if args.build else project / 'build/control-media-host'
logs = project / 'build/stream-reliability'
logs.mkdir(exist_ok=True)
profile = build / 'fault-test-plugins'
profile.mkdir(exist_ok=True)
plugin_root = Path(subprocess.check_output(
    ['pkg-config', '--variable=pluginsdir', 'gstreamer-1.0'], text=True).strip())
for plugin in ('coreelements', 'videotestsrc', 'audiotestsrc', 'x265', 'voaacenc',
               'audioparsers', 'videoparsersbad', 'srt',
               'mpegtsmux', 'mpegtsdemux', 'libav', 'faad', 'audioconvert', 'audioresample', 'audiorate'):
    original = plugin_root / ('libgst' + plugin + '.so')
    assert original.is_file(), str(original)
    link = profile / original.name
    if link.exists():
        assert link.resolve() == original.resolve(), str(link)
    else:
        link.symlink_to(original)
env = dict(os.environ, GST_PLUGIN_SYSTEM_PATH_1_0=str(profile),
           GST_PLUGIN_PATH_1_0='', GST_REGISTRY_1_0=str(build / 'fault-test-registry.bin'))
spec = importlib.util.spec_from_file_location('control_client', project / 'tools/control_client.py')
client = importlib.util.module_from_spec(spec)
spec.loader.exec_module(client)


class Service:
    def __init__(self, folder, backend, endpoint, label, denoise=False, vad=False):
        self.socket = str(Path(folder) / 'control.sock')
        self.process = subprocess.Popen([str(build / 'rk3576'), '--socket', self.socket,
            '--backend', backend, '--stream-url', endpoint]
            + (['--speech-denoise', 'on'] if denoise else [])
            + (['--speech-vad', 'on'] if vad else []), env=env,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.label = label
        self.counter = 0
        try:
            assert select.select([self.process.stdout], [], [], 5)[0], 'startup timed out'
            assert json.loads(self.process.stdout.readline())['ready']
        except BaseException:
            self.close()
            raise

    def rpc(self, kind, **extra):
        self.counter += 1
        result = client.exchange(self.socket, dict(schema_version=1,
            caller_instance_id='fault-test', request_id=f'r{self.counter}',
            command_type=kind, **extra))
        assert result['ok'], result
        return result

    def start(self, duration):
        result = self.rpc('start', ttl_ms=20000, arguments={'duration_ms': duration})
        return dict(task_id=result['task_id'], runtime_epoch=result['runtime_epoch'])

    def wait(self, task, states, timeout=8):
        deadline = time.monotonic() + timeout
        while True:
            result = self.rpc('get', **task)
            if result['state'] in states:
                return result
            assert result['state'] not in ('Completed', 'Cancelled', 'Failed'), result
            assert time.monotonic() < deadline, result
            time.sleep(.02)

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()
        try:
            stdout, stderr = self.process.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.kill()
            stdout, stderr = self.process.communicate()
            raise AssertionError('control service shutdown blocked')
        finally:
            self.process.stdout.close()
            self.process.stderr.close()
        (logs / (self.label + '-service.log')).write_text(stdout + stderr)
        assert self.process.returncode == 0, stderr


@contextlib.contextmanager
def service(backend, endpoint, label, denoise=False, vad=False):
    with tempfile.TemporaryDirectory(prefix='rk-stream-fault-') as folder:
        value = Service(folder, backend, endpoint, label, denoise, vad)
        try:
            yield value
        finally:
            value.close()


@contextlib.contextmanager
def peer(direction, endpoint, duration, label):
    with (logs / (label + '-peer.log')).open('w') as log:
        process = subprocess.Popen([str(build / 'media_stream'), direction, 'host',
            endpoint, str(duration)], env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            yield process
        finally:
            if process.poll() is None:
                process.kill()
            process.wait(timeout=5)


def wait_peer_progress(label, process):
    deadline = time.monotonic() + 6
    while True:
        text = (logs / (label + '-peer.log')).read_text()
        if 'local media progress' in text:
            return
        assert process.poll() is None, text
        assert time.monotonic() < deadline, 'peer media progress timed out: ' + text
        time.sleep(.02)


class FaultTests(unittest.TestCase):
    def test_denoised_publish_loopback(self):
        listener = 'srt://127.0.0.1:19874?mode=listener'
        caller = 'srt://127.0.0.1:19874?mode=caller'
        with service('publish', caller, 'denoised-publish', denoise=True, vad=True) as control:
            with peer('pull', listener, 5000, 'denoised-publish') as receiver:
                task = control.start(1200)
                final = control.wait(task, {'Completed'})
                self.assertGreater(final['streaming']['audio_buffers'], 0)
                self.assertGreater(final['streaming']['video_buffers'], 0)
                self.assertEqual(final['streaming']['timestamp_errors'], 0)
                voice = final['streaming']['speech']
                self.assertTrue(voice['enabled'] and voice['eos'], voice)
                self.assertGreater(voice['frames'], 0)
                self.assertEqual(voice['errors'], 0)
                wait_peer_progress('denoised-publish', receiver)
                (logs / 'denoised-publish.json').write_text(json.dumps(final, indent=2))

    def test_pull_source_loss_then_restart(self):
        listener = 'srt://127.0.0.1:19871?mode=listener'
        caller = 'srt://127.0.0.1:19871?mode=caller'
        with service('pull', listener, 'pull-loss') as control:
            task = control.start(12000)
            with peer('publish', caller, 15000, 'pull-loss') as source:
                control.wait(task, {'Running'})
                began = time.monotonic()
                source.kill()
                source.wait(timeout=5)
                final = control.wait(task, {'Failed', 'Completed'})
                elapsed = time.monotonic() - began
                self.assertLess(elapsed, 8)
                self.assertGreater(final['streaming']['video_buffers'], 0)
                (logs / 'pull-loss.json').write_text(json.dumps(dict(elapsed=elapsed, result=final), indent=2))
            task = control.start(700)
            with peer('publish', caller, 2500, 'pull-restart'):
                final = control.wait(task, {'Completed'})
                self.assertGreater(final['streaming']['audio_buffers'], 0)
                self.assertEqual(final['streaming']['last_error']['domain'], '')

    def test_publish_receiver_loss_then_cancel_and_restart(self):
        listener = 'srt://127.0.0.1:19872?mode=listener'
        caller = 'srt://127.0.0.1:19872?mode=caller'
        with service('publish', caller, 'publish-loss') as control:
            with peer('pull', listener, 15000, 'publish-loss') as receiver:
                task = control.start(12000)
                control.wait(task, {'Running'})
                wait_peer_progress('publish-loss', receiver)
                receiver.kill()
                receiver.wait(timeout=5)
                began = time.monotonic()
                control.rpc('cancel', **task)
                final = control.wait(task, {'Cancelled', 'Failed'}, timeout=5)
                elapsed = time.monotonic() - began
                self.assertLess(elapsed, 5)
                (logs / 'publish-cancel.json').write_text(json.dumps(dict(elapsed=elapsed, result=final), indent=2))
            with peer('pull', listener, 5000, 'publish-restart') as receiver:
                task = control.start(700)
                final = control.wait(task, {'Completed'})
                self.assertGreater(final['streaming']['video_buffers'], 0)
                wait_peer_progress('publish-restart', receiver)

    def test_srt_failure_has_safe_diagnostic(self):
        endpoint = 'srt://127.0.0.1:19873?mode=caller&streamid=private-stream-key'
        with service('pull', endpoint, 'srt-error') as control:
            for _ in range(2):
                task = control.start(1000)
                final = control.wait(task, {'Failed'})
                stream = final['streaming']
                diagnostic = stream['last_error']
                if not diagnostic['factory']:
                    self.assertIn('deadline', final['detail'])
                    diagnostic = stream['last_warning']
                self.assertEqual(diagnostic['factory'], 'srtsrc')
                self.assertIn(diagnostic['domain'], ('resource', 'external', 'stream', 'core'))
                self.assertNotEqual(diagnostic['code'], 0)
                self.assertNotIn('private-stream-key', json.dumps(final))
                self.assertNotIn('127.0.0.1', json.dumps(final))
                (logs / 'srt-diagnostic.json').write_text(json.dumps(final, indent=2))


if __name__ == '__main__':
    unittest.main(argv=['test_stream_faults.py'] + remaining)
