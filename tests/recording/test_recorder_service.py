#!/usr/bin/env python3
import argparse
import importlib.util
import json
from pathlib import Path
import select
import signal
import subprocess
import sys
import tempfile
import time
import unittest

parser = argparse.ArgumentParser()
parser.add_argument('--server', required=True)
parser.add_argument('--client', required=True)
args, rest = parser.parse_known_args()
loader = importlib.util.spec_from_file_location('client', args.client)
client = importlib.util.module_from_spec(loader)
loader.loader.exec_module(client)


class Service:
    def __init__(self, denoise=False, vad=False):
        self.denoise = denoise
        self.temp = tempfile.TemporaryDirectory(prefix='rk-rec-ipc-')
        self.folder = Path(self.temp.name)
        self.socket = str(self.folder/'control.sock')
        self.process = subprocess.Popen([args.server, '--socket', self.socket,
            '--backend', 'recording', '--artifact-dir', str(self.folder),
            '--speech-denoise', 'on' if denoise else 'off',
            '--speech-vad', 'on' if vad else 'off'],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        readable, _, _ = select.select([self.process.stdout], [], [], 5)
        if not readable:
            self.close()
            raise AssertionError('recorder service startup timed out')
        ready = json.loads(self.process.stdout.readline())
        assert ready['backend'] == ('host_synthetic_h265_aac_speex_recorder' if denoise
                                    else 'host_synthetic_h265_aac_recorder')
        self.counter = 0

    def rpc(self, kind, request=None, **extra):
        self.counter += 1
        response = client.exchange(self.socket, dict(schema_version=1,
            caller_instance_id='recorder-test', request_id=request or f'q{self.counter}',
            command_type=kind, **extra))
        assert response['ok'], response
        return response

    def start(self, request='record', ttl=5000, video=90, audio=150):
        return self.rpc('start', request, ttl_ms=ttl,
                        arguments=dict(video_buffers=video, audio_buffers=audio))

    def query(self, task):
        return self.rpc('get', task_id=task['task_id'], runtime_epoch=task['runtime_epoch'])

    def wait(self, task, predicate):
        deadline = time.monotonic() + 6
        result = None
        while time.monotonic() < deadline:
            result = self.query(task)
            if predicate(result):
                return result
            time.sleep(.01)
        raise AssertionError(f'recorder condition timed out: {result}')

    def close(self):
        if self.process.poll() is None:
            self.process.send_signal(signal.SIGTERM)
        try:
            out, error = self.process.communicate(timeout=5)
            assert self.process.returncode == 0, error
            if self.denoise:
                permitted = 'warning: The VAD has been replaced by a hack pending a complete rewrite'
                unexpected = [line for line in error.splitlines() if line != permitted]
                assert not unexpected, error
            else:
                assert not error, error
            assert not Path(self.socket).exists()
            self.final = json.loads(out.strip().splitlines()[-1])
        finally:
            self.temp.cleanup()


class RecorderIPC(unittest.TestCase):
    def setUp(self): self.service = Service()
    def tearDown(self):
        if self.service: self.service.close()

    def test_vad_shared_capture_cancel_and_restart(self):
        self.service.close()
        self.service = Service(denoise=True, vad=True)
        s = self.service
        task = s.start('vad-record', video=15, audio=25)
        final = s.wait(task, lambda x: x['state'] in ('Completed', 'Failed'))
        self.assertEqual(final['state'], 'Completed', final)
        voice = final['recording']['speech']
        self.assertTrue(voice['enabled'] and voice['eos'], voice)
        self.assertEqual(voice['samples'], 24000)
        self.assertEqual(voice['frames'], 50)
        self.assertEqual(voice['errors'], 0)
        self.assertEqual(voice['discontinuities'], 0)
        task = s.start('vad-cancel', video=90, audio=150)
        s.wait(task, lambda x: x['state'] == 'Running')
        s.rpc('cancel', task_id=task['task_id'], runtime_epoch=task['runtime_epoch'])
        cancelled = s.wait(task, lambda x: x['state'] == 'Cancelled')
        self.assertFalse(cancelled['recording']['speech']['clip_ready'])
        task = s.start('vad-restart', video=6, audio=7)
        final = s.wait(task, lambda x: x['state'] in ('Completed', 'Failed'))
        self.assertEqual(final['state'], 'Completed', final)
        self.assertEqual(final['recording']['speech']['samples'], 6720)
        self.assertEqual(final['recording']['speech']['errors'], 0)

    def test_optional_denoise_record_cancel_and_restart(self):
        self.service.close()
        self.service = Service(denoise=True)
        s = self.service
        self.assertEqual(s.rpc('status')['backend'], 'host_synthetic_h265_aac_speex_recorder')
        for request, video, audio in [('denoised', 15, 25), ('partial-tail', 6, 7)]:
            task = s.start(request, video=video, audio=audio)
            final = s.wait(task, lambda r: r['state'] in ('Completed', 'Failed'))
            self.assertEqual(final['state'], 'Completed', final)
            self.assertEqual(final['recording']['timestamp_errors'], 0)
            output = s.folder / final['artifact']
            decode = subprocess.run(['ffmpeg', '-v', 'error', '-i', str(output), '-f', 'null', '-'],
                                    capture_output=True, text=True, timeout=8)
            self.assertEqual(decode.returncode, 0, decode.stderr)
        task = s.start('denoise-cancel')
        s.wait(task, lambda r: r['state'] == 'Running')
        s.rpc('cancel', task_id=task['task_id'], runtime_epoch=task['runtime_epoch'])
        s.wait(task, lambda r: r['state'] == 'Cancelled')
        task = s.start('denoise-restart', video=6, audio=7)
        final = s.wait(task, lambda r: r['state'] in ('Completed', 'Failed'))
        self.assertEqual(final['state'], 'Completed', final)

    def test_h265_aac_mp4_dynamic_preview_and_decode(self):
        s = self.service
        task = s.start()
        s.wait(task, lambda r: r['state'] == 'Running')
        for _ in range(2):
            s.rpc('preview', task_id=task['task_id'], runtime_epoch=task['runtime_epoch'], arguments={'enabled': True})
            s.wait(task, lambda r: r['recording']['preview_attached'] and not r['recording']['preview_pending'])
            time.sleep(.12)
            s.rpc('preview', task_id=task['task_id'], runtime_epoch=task['runtime_epoch'], arguments={'enabled': False})
            s.wait(task, lambda r: not r['recording']['preview_attached'] and not r['recording']['preview_pending'])
        final = s.wait(task, lambda r: r['state'] == 'Completed')
        self.assertEqual(final['recording']['phase'], 'Ready')
        self.assertEqual(final['recording']['preview_changes'], 4)
        self.assertGreater(final['recording']['preview_buffers'], 0)
        self.assertEqual(final['recording']['video_buffers'], 90)
        self.assertEqual(final['recording']['audio_buffers'], 150)
        self.assertEqual(final['recording']['timestamp_errors'], 0)
        path = s.folder/final['artifact']
        self.assertTrue(path.is_file())
        self.assertFalse(Path(str(path)+'.partial').exists())
        probe = json.loads(subprocess.check_output(['ffprobe', '-v', 'error', '-show_streams',
            '-show_packets', '-of', 'json', str(path)], timeout=10, text=True))
        streams = {stream['codec_type']: stream for stream in probe['streams']}
        self.assertEqual(streams['video']['codec_name'], 'hevc')
        self.assertEqual(streams['audio']['codec_name'], 'aac')
        self.assertEqual((streams['video']['width'], streams['video']['height']), (320, 240))
        self.assertEqual(streams['audio']['sample_rate'], '48000')
        self.assertEqual(streams['audio']['channels'], 1)
        self.assertEqual(int(streams['video']['nb_frames']), 90)
        by_stream = {}
        for packet in probe['packets']:
            by_stream.setdefault(packet['stream_index'], []).append(float(packet['pts_time']))
        for pts in by_stream.values():
            self.assertTrue(all(a < b for a, b in zip(pts, pts[1:])))
        self.assertLess(abs(float(streams['video']['duration'])-float(streams['audio']['duration'])), .15)
        validator = Path(args.client).parent/'validate_recording.py'
        decode = subprocess.run([sys.executable, str(validator), str(path)],
            capture_output=True, text=True, timeout=10)
        self.assertEqual(decode.returncode, 0, decode.stderr)
        self.assertFalse(decode.stderr)
        self.assertTrue(json.loads(decode.stdout)['full_decode_passed'])

    def test_cancel_deadline_and_old_artifact_query(self):
        s = self.service
        task = s.start()
        s.wait(task, lambda r: r['state'] == 'Running')
        s.rpc('cancel', task_id=task['task_id'], runtime_epoch=task['runtime_epoch'])
        final = s.wait(task, lambda r: r['state'] == 'Cancelled')
        self.assertEqual(final['recording']['phase'], 'Cancelled')
        self.assertFalse(list(s.folder.glob('*.mp4')))
        self.assertTrue(list(s.folder.glob('*.partial')))
        expired = s.start('deadline', ttl=100)
        failure = s.wait(expired, lambda r: r['state'] == 'Failed')
        self.assertEqual(failure['task_error'], 'Deadline')
        first = s.start('short', video=6, audio=10)
        old = s.wait(first, lambda r: r['state'] == 'Completed')
        second = s.start('short-two', video=6, audio=10)
        self.assertEqual(s.query(first)['artifact'], old['artifact'])
        s.wait(second, lambda r: r['state'] == 'Completed')

    def test_no_overwrite_and_recovery(self):
        s = self.service
        epoch = s.rpc('status')['runtime_epoch']
        path = s.folder/f'recording-{epoch}-1-1.mp4'
        path.write_text('keep-existing-file')
        task = s.start('collision', video=6, audio=10)
        s.wait(task, lambda r: r['state'] == 'Failed')
        self.assertEqual(path.read_text(), 'keep-existing-file')
        self.assertFalse(Path(str(path)+'.partial').exists())
        second = s.start('next', video=6, audio=10)
        s.wait(second, lambda r: r['state'] == 'Completed')

    def test_cli_and_shutdown_during_recording(self):
        s = self.service
        result = subprocess.run([sys.executable, args.client, '--socket', s.socket,
            'start', '--video-buffers', '6', '--audio-buffers', '10', '--wait'],
            capture_output=True, text=True, timeout=8)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout.splitlines()[-1])['state'], 'Completed')
        task = s.start('shutdown', ttl=30000, video=1800, audio=3000)
        s.wait(task, lambda r: r['state'] == 'Running')
        s.process.send_signal(signal.SIGTERM)
        out, error = s.process.communicate(timeout=5)
        self.assertEqual(s.process.returncode, 0, error)
        self.assertFalse(error)
        self.assertFalse((s.folder/f"recording-{task['runtime_epoch']}-{task['task_id']}-{task['task_id']}.mp4").exists())
        self.assertFalse(Path(s.socket).exists())
        s.temp.cleanup(); self.service = None


if __name__ == '__main__':
    unittest.main(argv=[sys.argv[0], *rest], verbosity=2)
