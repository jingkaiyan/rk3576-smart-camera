"""Real DDS clients and Unix IPC must observe the same C++ task owner."""
import argparse
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time


def command(kind, request, caller='dds-test', **extra):
    return dict(schema_version=1, request_id=request, caller_instance_id=caller,
                command_type=kind, **extra)


def receive_exact(connection, length):
    data = bytearray()
    while len(data) < length:
        chunk = connection.recv(length - len(data))
        if not chunk:
            raise RuntimeError('Truncated IPC response')
        data.extend(chunk)
    return data


class Verification:
    def __init__(self, args, folder):
        self.args = args
        self.folder = folder
        self.path = folder / 'control.sock'
        self.key = folder / 'control.key'
        self.key.write_bytes(os.urandom(32))
        self.key.chmod(0o600)
        self.bad_key = folder / 'wrong.key'
        self.bad_key.write_bytes(os.urandom(32))
        self.bad_key.chmod(0o600)
        self.server = None
        self.log = None
        self.results = {}

    def start(self, extra=()):
        self.log = (self.folder / 'server.log').open('a')
        self.server = subprocess.Popen([
            self.args.server, '--socket', str(self.path), '--backend', 'simulation',
            '--dds-key-file', str(self.key), '--dds-service', 'contract', '--dds-domain', '73',
            *extra],
            stdout=self.log, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            if self.server.poll() is not None:
                raise RuntimeError('Task server exited during initialization')
            try:
                return self.ipc(command('status', 'boot'))['runtime_epoch']
            except (OSError, RuntimeError):
                time.sleep(.02)
        raise RuntimeError('Task server startup timeout')

    def stop(self):
        if self.server and self.server.poll() is None:
            self.server.terminate()
            try:
                self.server.wait(timeout=8)
            except subprocess.TimeoutExpired:
                self.server.kill()
                self.server.wait(timeout=3)
                raise RuntimeError('Task server did not cleanly stop')
        if self.log:
            self.log.close()

    def ipc(self, message):
        payload = json.dumps(message).encode()
        with socket.socket(socket.AF_UNIX) as connection:
            connection.settimeout(3)
            connection.connect(str(self.path))
            connection.sendall(struct.pack('!I', len(payload)) + payload)
            length, = struct.unpack('!I', receive_exact(connection, 4))
            assert 0 < length <= 65536
            return json.loads(receive_exact(connection, length))

    def dds(self, message, epoch='', wrong_key=False):
        arguments = [self.args.client, '--key-file', str(self.bad_key if wrong_key else self.key),
                     '--service', 'contract', '--domain', '73', '--timeout-ms',
                     '1700' if wrong_key else '5000']
        if epoch:
            arguments += ['--epoch', epoch]
        run = subprocess.run(arguments, input=json.dumps(message), text=True,
                             capture_output=True, timeout=8)
        if wrong_key:
            assert run.returncode == 2, (run.returncode, run.stderr)
            return None
        assert run.returncode == 0, (run.returncode, run.stdout, run.stderr)
        lines = [line for line in run.stdout.splitlines() if line.startswith('{')]
        assert len(lines) == 1, run.stdout
        return json.loads(lines[0])

    def final(self, task, epoch):
        request = command('get', 'local-observe', task_id=task, runtime_epoch=epoch)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            response = self.ipc(request)
            if response.get('state') in ('Completed', 'Cancelled', 'Failed'):
                return response['state']
            time.sleep(.01)
        raise RuntimeError('Task did not reach a final state')

    def verify(self):
        epoch = self.start()
        status = self.dds(command('status', 'hello'))
        assert status['ok'] and status['runtime_epoch'] == epoch
        self.results['discovery_and_single_owner'] = True

        start = command('start', 'start-one', ttl_ms=15000,
                        arguments=dict(video_buffers=450, audio_buffers=700))
        self.dds(start, epoch, wrong_key=True)
        assert self.dds(start)['error'] == 'StaleEpoch'
        accepted = self.dds(start, epoch)
        assert accepted['ok'] and not accepted['replay']
        task = accepted['task_id']
        observed = self.ipc(command('get', 'observe', task_id=task, runtime_epoch=epoch))
        assert observed['ok'] and observed['state'] in ('Preparing', 'Running')
        self.results['wrong_key_and_missing_epoch_rejected'] = True
        self.results['dds_start_visible_through_unix_ipc'] = True

        replay = self.dds(start, epoch)
        assert replay['task_id'] == task and replay['replay']
        conflict = command('start', 'start-one', ttl_ms=15000,
                           arguments=dict(video_buffers=400, audio_buffers=700))
        assert self.dds(conflict, epoch)['error'] == 'Conflict'
        self.results['duplicate_no_second_task_and_conflict_rejected'] = True

        unauthorized_cancel = command('cancel', 'other-cancel', caller='other-client',
                                      task_id=task, runtime_epoch=epoch)
        assert self.dds(unauthorized_cancel, epoch)['error'] == 'NotFound'
        cancel = command('cancel', 'cancel-one', task_id=task, runtime_epoch=epoch)
        assert self.dds(cancel, epoch)['ok']
        assert self.final(task, epoch) == 'Cancelled'
        self.results['cancel_owner_isolation_and_backend_cleanup'] = True

        short = command('start', 'short', ttl_ms=5000,
                        arguments=dict(video_buffers=3, audio_buffers=3))
        completed = self.dds(short, epoch)
        assert completed['ok']
        assert self.final(completed['task_id'], epoch) == 'Completed'
        query = self.dds(command('get', 'final-query', task_id=completed['task_id'],
                                 runtime_epoch=epoch), epoch)
        assert query['ok'] and query['state'] == 'Completed'
        replay = self.dds(short, epoch)
        assert replay['replay'] and replay['task_id'] == completed['task_id']
        self.results['completed_query_and_terminal_replay'] = True

        expiring = command('start', 'expires', ttl_ms=100,
                           arguments=dict(video_buffers=450, audio_buffers=700))
        deadline_task = self.dds(expiring, epoch)
        assert deadline_task['ok']
        assert self.final(deadline_task['task_id'], epoch) == 'Failed'
        self.results['task_deadline_cancels_and_releases_backend'] = True

        invalid = command('status', 'invalid', unexpected=True)
        assert self.dds(invalid)['error'] == 'InvalidArgument'
        self.results['strict_existing_protocol_reused'] = True

        running = command('start', 'restart-active', ttl_ms=15000,
                          arguments=dict(video_buffers=450, audio_buffers=700))
        assert self.dds(running, epoch)['ok']
        self.stop()
        new_epoch = self.start()
        assert new_epoch != epoch
        assert self.dds(running, epoch)['error'] == 'StaleEpoch'
        old_get = command('get', 'old-query', task_id=task, runtime_epoch=epoch)
        assert self.dds(old_get, epoch)['error'] == 'StaleEpoch'
        self.results['restart_epoch_fences_old_commands'] = True
        # Deliberately do not adopt the new epoch and replay an old command.
        # Persisted task reconciliation is a separate stage-3 contract.


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--server', required=True)
    parser.add_argument('--client', required=True)
    parser.add_argument('--work', required=True)
    args = parser.parse_args()
    work = Path(args.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='dds-', dir=work) as name:
        verification = Verification(args, Path(name))
        try:
            verification.verify()
            result = dict(passed=True, checks=verification.results,
                          scope='real loopback DDS and synthetic Gst backend; no camera/MIC')
            (work / 'dds-control-result.json').write_text(json.dumps(result, indent=2))
            print(json.dumps(result))
        finally:
            verification.stop()
            (work / 'dds-server.log').write_bytes((Path(name) / 'server.log').read_bytes())


if __name__ == '__main__':
    main()
