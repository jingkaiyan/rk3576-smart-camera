"""Real service/DDS/IPC tests with durable receipts, SIGKILL and SQLite contention."""
import argparse
import json
from pathlib import Path
import sqlite3
import subprocess
import tempfile
import time
import sys

from test_dds_control_service import Verification, command


class RecoveryVerification(Verification):
    def start(self):
        self.journal = self.folder / 'tasks.sqlite'
        return super().start(['--task-store', str(self.journal)])

    def query(self, task, task_epoch):
        return self.ipc(command('get', 'lookup', task_id=task, runtime_epoch=task_epoch))

    def renew(self, task, epoch, sequence, caller='dds-test'):
        return command('renew', 'lease-' + str(sequence), caller=caller,
                       task_id=task, runtime_epoch=epoch, lease_sequence=sequence)

    def cli(self, *arguments):
        client = Path(__file__).resolve().parents[2] / 'tools/control_client.py'
        return subprocess.run([sys.executable, str(client), '--socket', str(self.path),
                               '--caller', 'dds-test', *arguments],
                              capture_output=True, text=True, timeout=8)

    def crash(self):
        self.server.kill()
        assert self.server.wait(timeout=3) == -9
        self.log.close()

    def verify(self):
        epoch = self.start()
        leased = command('start', 'leased', ttl_ms=30000, lease_ms=5000,
                         arguments=dict(video_buffers=1800, audio_buffers=3000))
        accepted = self.dds(leased, epoch)
        assert accepted['ok'] and accepted['lease_ms'] == 5000
        task = accepted['task_id']
        renewed = self.dds(self.renew(task, epoch, 1), epoch)
        assert renewed['ok'] and not renewed['replay'] and renewed['lease_sequence'] == 1
        before = self.query(task, epoch)['lease_remaining_ms']
        time.sleep(.12)
        duplicate = self.ipc(self.renew(task, epoch, 1))
        assert duplicate['ok'] and duplicate['replay']
        assert duplicate['lease_remaining_ms'] <= before - 80
        cli = self.cli('renew', '--task', str(task), '--epoch', epoch, '--sequence', '2')
        assert cli.returncode == 0 and json.loads(cli.stdout)['lease_sequence'] == 2
        assert self.ipc(self.renew(task, epoch, 1))['error'] == 'StaleLease'
        assert self.ipc(self.renew(task, epoch, 4))['error'] == 'StaleLease'
        assert self.ipc(self.renew(task, epoch, 3, caller='other'))['error'] == 'NotFound'
        assert self.ipc(command('cancel', 'cancel', task_id=task, runtime_epoch=epoch))['ok']
        assert self.final(task, epoch) == 'Cancelled'
        assert self.ipc(self.renew(task, epoch, 3))['error'] == 'AlreadyFinal'
        self.results['dds_renewal_duplicate_and_sequence_guards'] = True

        expiring = command('start', 'expiry', ttl_ms=10000, lease_ms=1000,
                           arguments=dict(video_buffers=450, audio_buffers=700))
        expired = self.ipc(expiring)['task_id']
        assert self.final(expired, epoch) == 'Failed'
        assert self.query(expired, epoch)['task_error'] == 'LeaseExpired'
        self.results['lease_expiry_waits_for_backend_cleanup'] = True

        short = command('start', 'completed', ttl_ms=5000,
                        arguments=dict(video_buffers=3, audio_buffers=3))
        completed = self.ipc(short)['task_id']
        assert self.final(completed, epoch) == 'Completed'
        active_command = command('start', 'crashed', ttl_ms=30000, lease_ms=5000,
                                 arguments=dict(video_buffers=1800, audio_buffers=3000))
        active = self.ipc(active_command)['task_id']
        assert self.query(active, epoch)['state'] in ('Preparing', 'Running')
        self.crash()
        fresh_epoch = self.start()
        assert fresh_epoch != epoch
        recovered = self.query(active, epoch)
        assert recovered['ok'] and recovered['state'] == 'Interrupted'
        assert recovered['task_error'] == 'Interrupted' and recovered['task_epoch'] == epoch
        assert not recovered['lease_active']
        assert self.query(completed, epoch)['state'] == 'Completed'
        assert self.query(expired, epoch)['task_error'] == 'LeaseExpired'
        replay = self.dds(active_command, fresh_epoch)
        assert replay['ok'] and replay['replay'] and replay['task_id'] == active
        assert replay['task_epoch'] == epoch and replay['state'] == 'Interrupted'
        assert self.dds(short, fresh_epoch)['task_id'] == completed
        cli = self.cli('--request-id', 'completed', 'start', '--video-buffers', '3',
                       '--audio-buffers', '3', '--ttl-ms', '5000', '--wait')
        assert cli.returncode == 0, cli.stderr
        cli = self.cli('--request-id', 'crashed', 'start', '--video-buffers', '1800',
                       '--audio-buffers', '3000', '--ttl-ms', '30000',
                       '--lease-ms', '5000', '--wait')
        assert cli.returncode == 1 and json.loads(cli.stdout)['state'] == 'Interrupted'
        self.results['cli_renew_and_cross_boot_receipt_handling'] = True
        assert self.dds(active_command, epoch)['error'] == 'StaleEpoch'
        changed = dict(active_command, lease_ms=1000)
        assert self.dds(changed, fresh_epoch)['error'] == 'Conflict'
        self.results['sigkill_reconciles_active_without_replay'] = True
        self.results['terminal_receipts_and_cross_boot_idempotency_retained'] = True
        self.results['new_session_header_separate_from_historical_task_epoch'] = True

        next_command = dict(active_command, request_id='after-recovery')
        new_task = self.ipc(next_command)
        assert new_task['ok'] and not new_task['replay'] and new_task['task_id'] > active
        assert new_task['task_epoch'] == fresh_epoch
        # Wait for Started to be durable before deliberately blocking the store.
        end = time.monotonic() + 2
        while self.query(new_task['task_id'], fresh_epoch)['state'] == 'Preparing':
            assert time.monotonic() < end
            time.sleep(.01)
        database = sqlite3.connect(self.journal, timeout=2)
        try:
            database.execute('BEGIN EXCLUSIVE')
            try:
                reply = self.ipc(self.renew(new_task['task_id'], fresh_epoch, 1))
                assert not reply['ok'], 'Never acknowledge an uncommitted renewal'
            except (OSError, RuntimeError):
                pass
            assert self.server.wait(timeout=4) != 0, 'Storage failure must stop the owner'
        finally:
            database.rollback()
            database.close()
            self.log.close()
        final_epoch = self.start()
        assert final_epoch != fresh_epoch
        assert self.query(new_task['task_id'], fresh_epoch)['state'] == 'Interrupted'
        self.results['sqlite_write_failure_fails_closed_and_recovers'] = True

        competitor_log = (self.folder / 'competitor.log').open('w')
        try:
            competitor = subprocess.run([
                self.args.server, '--socket', str(self.folder / 'other.sock'),
                '--backend', 'simulation', '--task-store', str(self.journal)],
                stdout=competitor_log, stderr=subprocess.STDOUT, timeout=5)
            assert competitor.returncode != 0
        finally:
            competitor_log.close()
        assert self.ipc(command('status', 'still-owner'))['runtime_epoch'] == final_epoch
        self.results['exclusive_journal_owner'] = True
        live_inode = self.path.stat().st_ino
        run = subprocess.run([self.args.server, '--socket', str(self.path),
                              '--backend', 'simulation'], capture_output=True, timeout=5)
        assert run.returncode != 0 and self.path.stat().st_ino == live_inode
        blocked = self.folder / 'ordinary-file'
        blocked.write_text('preserve this file')
        run = subprocess.run([self.args.server, '--socket', str(blocked),
                              '--backend', 'simulation'], capture_output=True, timeout=5)
        assert run.returncode != 0 and blocked.read_text() == 'preserve this file'
        link = self.folder / 'socket-symlink'
        link.symlink_to(blocked)
        run = subprocess.run([self.args.server, '--socket', str(link),
                              '--backend', 'simulation'], capture_output=True, timeout=5)
        assert run.returncode != 0 and link.is_symlink()
        assert blocked.read_text() == 'preserve this file'
        self.results['stale_socket_recovered_without_clobbering_live_or_regular_paths'] = True


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--server', required=True)
    parser.add_argument('--client', required=True)
    parser.add_argument('--work', required=True)
    args = parser.parse_args()
    work = Path(args.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='recovery-', dir=work) as name:
        verification = RecoveryVerification(args, Path(name))
        try:
            verification.verify()
            result = dict(passed=True, checks=verification.results,
                          scope='Ubuntu real DDS/IPC, synthetic Gst and actual process/DB faults')
            (work / 'task-recovery-result.json').write_text(json.dumps(result, indent=2))
            print(json.dumps(result))
        finally:
            verification.stop()
            (work / 'task-recovery-server.log').write_bytes((Path(name) / 'server.log').read_bytes())


if __name__ == '__main__':
    main()
