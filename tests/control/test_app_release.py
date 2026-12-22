"""Filesystem transaction tests. No board, media or privileged writes."""
import importlib.util
import io
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest
from unittest.mock import patch

SCRIPT = Path(sys.argv[1]).resolve()
sys.argv = sys.argv[:1]
spec = importlib.util.spec_from_file_location('release', SCRIPT)
release = importlib.util.module_from_spec(spec)
spec.loader.exec_module(release)
IDENTITY = dict(system='Linux', machine='aarch64', kernel='unit', compatible=['rockchip,rk3576'])


def elf(marker):
    return b'\x7fELF\x02\x01' + bytes(12) + (183).to_bytes(2, 'little') + marker


class TransactionTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.root = Path(self.folder.name) / 'project'
        self.root.mkdir()
        self.mock_identity = patch.object(release, 'identity', return_value=IDENTITY)
        self.mock_identity.start()
        system = Path(self.folder.name) / 'system.so'
        system.write_bytes(b'pinned-system-runtime')
        self.mock_system = patch.object(release, 'SYSTEM_RUNTIME', (str(system),))
        self.mock_system.start()
        for prefix in release.RUNTIME:
            directory = self.root / prefix
            directory.mkdir(parents=True, exist_ok=True)
            (directory / 'runtime.so').write_bytes(b'pinned-runtime')
        for name in (*release.ESSENTIAL, *release.BOOTSTRAP, 'config/qt-kms.json'):
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'pinned-bootstrap')
        for name in release.MANAGED:
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(elf(b'old-' + name.encode()))
            path.chmod(0o775)
        self.before = {name: (self.root / name).read_bytes() for name in release.MANAGED}
        self.baseline = release.baseline(self.root)
        self.source = Path(self.folder.name) / 'source'
        self.source.mkdir()
        for name in release.MANAGED:
            path = self.source / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(elf(b'new-' + name.encode()))
        self.package = Path(self.folder.name) / 'application.tgz'
        self.built = release.make(self.source, self.package, 'rc1', self.baseline)

    def tearDown(self):
        self.mock_identity.stop()
        self.mock_system.stop()
        self.folder.cleanup()

    def assert_original(self):
        for name in release.MANAGED:
            self.assertEqual((self.root / name).read_bytes(), self.before[name])
            self.assertEqual((self.root / name).stat().st_mode & 0o777, 0o775)

    def install(self, **kwargs):
        return release.install(self.root, self.package, self.built['sha256'], **kwargs)

    def test_reproducible_package(self):
        second = Path(self.folder.name) / 'second.tgz'
        built = release.make(self.source, second, 'rc1', self.baseline)
        self.assertEqual(built['sha256'], self.built['sha256'])

    def test_install_idempotence_and_exact_rollback(self):
        value = self.install()
        self.assertTrue(value['transaction'])
        self.assertTrue(self.install()['unchanged'])
        release.rollback(self.root)
        self.assert_original()
        self.assertFalse((self.root / '.app-release/pending.json').exists())

    def test_private_state_and_userdata_untouched(self):
        path = self.root / 'config/user-preferences.json'
        path.write_bytes(b'private-state')
        self.install()
        release.rollback(self.root)
        self.assertEqual(path.read_bytes(), b'private-state')
        self.assertEqual((self.root / '.app-release').stat().st_mode & 0o777, 0o700)

    def test_system_runtime_mismatch_does_not_mutate(self):
        Path(release.SYSTEM_RUNTIME[0]).write_bytes(b'changed-system-library')
        with self.assertRaises(RuntimeError):
            self.install()
        self.assert_original()

    def test_digest_mismatch_does_not_mutate(self):
        with self.assertRaises(RuntimeError):
            release.install(self.root, self.package, '0' * 64)
        self.assert_original()

    def test_runtime_mismatch_does_not_mutate(self):
        (self.root / release.ESSENTIAL[0]).write_bytes(b'different-Qt')
        with self.assertRaises(RuntimeError):
            self.install()
        self.assert_original()

    def test_wrong_kernel_does_not_mutate(self):
        with patch.object(release, 'identity', return_value={**IDENTITY, 'kernel': 'other'}):
            with self.assertRaises(RuntimeError):
                self.install()
        self.assert_original()

    def test_in_process_write_failure_auto_restores_all_files(self):
        def failure(count):
            if count == 1:
                raise OSError('simulated write failure')
        with self.assertRaises(OSError):
            self.install(checkpoint=failure)
        self.assert_original()
        self.assertFalse((self.root / '.app-release/pending.json').exists())

    def test_sigkill_recovery_and_pending_start_refusal(self):
        for boundary in (1, 3):
            with self.subTest(boundary=boundary):
                pid = os.fork()
                if pid == 0:
                    self.install(checkpoint=lambda count: os.kill(os.getpid(), signal.SIGKILL) if count == boundary else None)
                    os._exit(5)
                _, status = os.waitpid(pid, 0)
                self.assertTrue(os.WIFSIGNALED(status))
                with self.assertRaises(RuntimeError):
                    with release.lease(self.root):
                        pass
                self.assertTrue(release.recover(self.root)['recovered'])
                self.assert_original()

    def test_external_edit_is_not_overwritten_by_rollback(self):
        self.install()
        path = self.root / release.MANAGED[0]
        path.write_bytes(b'operator-build')
        with self.assertRaises(RuntimeError):
            release.rollback(self.root)
        self.assertEqual(path.read_bytes(), b'operator-build')

    def test_live_application_lease_refuses_install(self):
        with release.lease(self.root):
            with self.assertRaises(BlockingIOError):
                self.install()
        self.assert_original()

    def test_state_symlink_refused(self):
        (self.root / '.app-release').symlink_to(Path(self.folder.name))
        with self.assertRaises(RuntimeError):
            with release.lease(self.root):
                pass
        self.assert_original()

    def test_managed_symlink_refused(self):
        path = self.root / release.MANAGED[0]
        path.unlink()
        outside = Path(self.folder.name) / 'operator-file'
        outside.write_bytes(b'preserve')
        path.symlink_to(outside)
        with self.assertRaises(RuntimeError):
            self.install()
        self.assertEqual(outside.read_bytes(), b'preserve')

    def test_unsafe_duplicate_and_link_archives_rejected(self):
        for kind in ('traversal', 'duplicate', 'link'):
            with self.subTest(kind=kind):
                package = Path(self.folder.name) / (kind + '.tgz')
                with tarfile.open(package, 'w:gz') as archive:
                    entry = tarfile.TarInfo('../escape' if kind == 'traversal' else 'manifest.json')
                    if kind == 'link':
                        entry.type = tarfile.SYMTYPE
                        entry.linkname = '/etc/passwd'
                        archive.addfile(entry)
                    else:
                        entry.size = 2
                        archive.addfile(entry, io.BytesIO(b'{}'))
                        if kind == 'duplicate':
                            archive.addfile(entry, io.BytesIO(b'{}'))
                with self.assertRaises(RuntimeError):
                    release.unpack(package)
        self.assert_original()

    def test_non_arm_payload_refused(self):
        (self.source / release.MANAGED[0]).write_bytes(b'not-ELF')
        with self.assertRaises(RuntimeError):
            release.make(self.source, Path(self.folder.name) / 'wrong.tgz', 'wrong', self.baseline)

    def test_cli_argument_parsing_and_guard(self):
        process = subprocess.run([sys.executable, str(SCRIPT), 'guard', '--project', str(self.root)],
                                 capture_output=True, text=True, timeout=5)
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertTrue(json.loads(process.stdout)['clean'])

    def test_corrupt_backup_refused_before_any_rollback_write(self):
        self.install()
        state = self.root / '.app-release'
        pointer = json.loads((state / 'last.json').read_text())
        (state / 'transactions' / pointer['id'] / '0.before').write_bytes(b'bad-backup')
        before = {name: (self.root / name).read_bytes() for name in release.MANAGED}
        with self.assertRaises(RuntimeError):
            release.rollback(self.root)
        self.assertEqual(before, {name: (self.root / name).read_bytes() for name in release.MANAGED})

    def test_history_pointer_does_not_embed_unbounded_history(self):
        for index in range(20):
            package = Path(self.folder.name) / f'version-{index}.tgz'
            built = release.make(self.source, package, f'v{index}', self.baseline)
            release.install(self.root, package, built['sha256'])
        state = self.root / '.app-release'
        self.assertLess((state / 'last.json').stat().st_size, 64)
        record = release.last_transaction(state)
        self.assertEqual(set(record['old_last']), {'id'})
        self.assertLess(len(release.encode(record)), 8192)

    def test_decompression_budget_refuses_bomb(self):
        import gzip
        package = Path(self.folder.name) / 'compressed.tgz'
        with gzip.open(package, 'wb') as stream:
            stream.write(bytes(2 * 1048576 + 49))
        with patch.object(release, 'MAX_FILE', 16):
            with self.assertRaises(RuntimeError):
                release.unpack(package)

    def test_launcher_holds_lease_until_graceful_child_exit(self):
        application = self.root / release.MANAGED[0]
        marker = self.root / 'child.pid'
        application.write_text('#!/usr/bin/env python3\nimport os,signal,sys,time\n'
            'signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))\n'
            'open(sys.argv[1], "w").write(str(os.getpid()))\n'
            'while True: time.sleep(.02)\n')
        application.chmod(0o755)
        process = subprocess.Popen([sys.executable, str(SCRIPT), 'launch', '--project', str(self.root),
            '--', str(application), str(marker)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 3
            while not marker.exists() and time.monotonic() < deadline:
                time.sleep(.02)
            self.assertTrue(marker.exists())
            with self.assertRaises(BlockingIOError):
                with release.lease(self.root, True):
                    pass
            process.send_signal(signal.SIGHUP)
            self.assertEqual(process.wait(timeout=4), 0)
            with release.lease(self.root, True):
                pass
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=4)
            process.communicate(timeout=2)


if __name__ == '__main__':
    unittest.main(verbosity=2)
