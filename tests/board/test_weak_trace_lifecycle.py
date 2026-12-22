"""Private tracing must be opt-in, archived once and cleaned after failure."""
import tempfile
from pathlib import Path
from unittest import TestCase, main
from unittest.mock import patch
import verify_weak_network as test


class TraceLifecycleTest(TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.settings = patch.multiple(test, OUT=Path(self.directory.name),
                                      TRACE_GAPS=True, trace_created=False, trace_archived=False)
        self.settings.start()
        self.addCleanup(self.settings.stop)

    def test_disabled_never_touches_board(self):
        with patch.object(test, 'TRACE_GAPS', False), patch.object(test, 'remote') as remote:
            test.prepare_gap_trace()
            test.trace_capture_scheduler()
            test.archive_gap_trace()
            test.remove_gap_trace()
            remote.assert_not_called()

    def test_archive_once_and_remove_only_owned_instance(self):
        test.trace_created = True
        with patch.object(test, 'remote', return_value='0\n') as remote:
            test.archive_gap_trace()
            count = remote.call_count
            test.archive_gap_trace()
            self.assertEqual(count, remote.call_count)
            test.remove_gap_trace()
            self.assertFalse(test.trace_created)
            self.assertIn(test.TRACE_PATH, remote.call_args.args[0])
        self.assertEqual((test.OUT / 'video.trace').read_text(), '# trace_clock: mono\n0\n')

    def test_partial_setup_still_owned_for_cleanup(self):
        with patch.object(test, 'remote', side_effect=['', RuntimeError('setup failed')]):
            with self.assertRaises(RuntimeError):
                test.prepare_gap_trace()
        self.assertTrue(test.trace_created)
        with patch.object(test, 'remote', return_value='0\n'):
            test.remove_gap_trace()
        self.assertFalse(test.trace_created)

    def test_existing_instance_failure_not_claimed(self):
        with patch.object(test, 'remote', side_effect=RuntimeError('mkdir failed')):
            with self.assertRaises(RuntimeError):
                test.prepare_gap_trace()
        self.assertFalse(test.trace_created)


if __name__ == '__main__':
    main()
