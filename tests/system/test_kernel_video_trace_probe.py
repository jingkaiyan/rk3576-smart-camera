"""Independent ftrace fixtures: queue identity, timestamp precision and loss gates."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

PROBE = sys.argv.pop(1)


def event(name, micros, fields, pid=529, cpu=3):
    seconds, fraction = divmod(micros, 1_000_000)
    return f' camera:src-{pid} [{cpu:03d}] ..... {seconds}.{fraction:06d}: {name}: {fields}\n'


def fixture():
    lines = ['# trace_clock: mono\n']
    for i in range(3):
        done = 1_000_000 + i * 16_667
        stamp = (done - 29_000) * 1000 + 54
        common = f'owner = abc, index = {i % 2}, timestamp = {stamp}'
        lines += [
            event('vb2_buf_done', done, common, 0),
            event('sched_wakeup', done + 20, 'pid=529'),
            event('sched_switch', done + 80, 'prev_pid=0 next_pid=529'),
            event('vb2_dqbuf', done + 100, common),
            event('v4l2_dqbuf', done + 103,
                  f'minor = 51, index = {i % 2}, timestamp = {stamp // 1000 * 1000}, '
                  f'flags = TIMESTAMP_MONOTONIC, sequence = {100 + i}'),
            event('v4l2_qbuf', done + 4000, f'minor = 51, index = {i % 2}', 532),
        ]
    return ''.join(lines)


def stage_fixture():
    trace = fixture()
    names = ['raw_queued', 'raw_dequeued', 'readback_kick', 'mi_complete',
             'tasklet_queued', 'tasklet_run']
    offsets = [-13000, -12950, -12800, -100, -80, -50]
    for i in range(3):
        done = 1_000_000 + i * 16_667
        stamp = (done - 29_000) * 1000 + 54
        for name, offset in zip(names, offsets):
            index = -1 if name.startswith('raw_') or name == 'readback_kick' else i % 2
            trace += event('rkisp_frame_stage', done + offset,
                           f'dev=2 stream=0 sequence={100 + i} index={index} '
                           f'timestamp={stamp} depth=1 stage={name}', 0)
    return trace


class ProbeTest(unittest.TestCase):
    def run_probe(self, trace, stats=None):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'trace').write_text(trace)
            (root / 'stats').write_text(stats or 'overrun: 0\ncommit overrun: 0\ndropped events: 0\n')
            result = subprocess.run([PROBE, str(root / 'trace'), str(root / 'stats'), '51',
                                     str(root / 'frames.csv')], capture_output=True, text=True)
            return result

    def test_exact_precision_and_buffer_reuse(self):
        result = self.run_probe(fixture())
        self.assertEqual(result.returncode, 0, result.stderr)
        data = json.loads(result.stdout)
        self.assertEqual(data['frames'], 3)
        self.assertEqual(data['sequence_gaps'], 0)
        self.assertAlmostEqual(data['done_to_ioctl_dq']['p99_ms'], 0.103)
        self.assertAlmostEqual(data['dq_to_qbuf_hold']['p50_ms'], 3.897)
        self.assertAlmostEqual(data['capture_wakeup_to_run']['p99_ms'], 0.060)
        self.assertAlmostEqual(data['buffer_timestamp_to_ioctl_dq']['p50_ms'], 29.102946)
        self.assertEqual(data['capture_runs_by_cpu'], [{'cpu': 3, 'switch_ins': 3}])
        self.assertEqual(data['irqs'], [])

    def test_irq_pairs_use_cpu_and_irq_identity(self):
        trace = fixture() + ''.join([
            event('irq_handler_entry', 1_000_010, 'irq=83 name=cif', 0, 0),
            event('irq_handler_entry', 1_000_020, 'irq=83 name=cif', 0, 4),
            event('irq_handler_exit', 1_000_060, 'irq=83 ret=handled', 0, 0),
            event('irq_handler_exit', 1_000_100, 'irq=83 ret=handled', 0, 4),
            event('irq_handler_exit', 999_000, 'irq=94 ret=handled', 0, 4),
            event('irq_handler_entry', 1_100_000, 'irq=94 name=isp', 0, 4),
        ])
        result = self.run_probe(trace)
        self.assertEqual(result.returncode, 0, result.stderr)
        first, boundary = json.loads(result.stdout)['irqs']
        self.assertEqual(first['entries_by_cpu'],
                         [{'cpu': 0, 'entries': 1}, {'cpu': 4, 'entries': 1}])
        self.assertEqual(first['handler_interval']['samples'], 2)
        self.assertAlmostEqual(first['handler_interval']['p50_ms'], 0.05)
        self.assertAlmostEqual(first['handler_interval']['p99_ms'], 0.08)
        self.assertEqual(boundary['leading_exits'], 1)
        self.assertEqual(boundary['trailing_entries'], 1)
        self.assertEqual(boundary['handler_interval']['samples'], 0)

    def test_duplicate_irq_entry_is_not_silently_repaired(self):
        trace = fixture() + event('irq_handler_entry', 900_000, 'irq=83', 0, 0)
        trace += event('irq_handler_entry', 900_010, 'irq=83', 0, 0)
        result = self.run_probe(trace)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Repeated IRQ entry', result.stderr)

    def test_other_process_same_timestamp_does_not_cross_pair(self):
        extra = event('vb2_dqbuf', 1_000_101,
                      'owner = other, index = 0, timestamp = 971000054', 999)
        result = self.run_probe(fixture() + extra)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)['queue_owner'], 'abc')

    def test_ambiguous_owner_rejected(self):
        extra = event('vb2_dqbuf', 1_000_101,
                      'owner = other, index = 0, timestamp = 971000099')
        result = self.run_probe(fixture() + extra)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Ambiguous', result.stderr)

    def test_missing_middle_completion_rejected(self):
        trace = ''.join(line for line in fixture().splitlines(True)
                        if not ('vb2_buf_done:' in line and 'index = 1' in line))
        result = self.run_probe(trace)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Completion missing', result.stderr)

    def test_leading_boundary_reported(self):
        trace = ''.join(line for line in fixture().splitlines(True)
                        if not ('vb2_buf_done:' in line and '971000054' in line))
        result = self.run_probe(trace)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)['leading_without_done'], 1)

    def test_reuse_without_return_rejected(self):
        trace = ''.join(line for line in fixture().splitlines(True)
                        if not ('v4l2_qbuf:' in line and '1.004000:' in line))
        result = self.run_probe(trace)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('reused without QBUF', result.stderr)

    def test_trace_loss_rejected(self):
        result = self.run_probe(fixture(), 'overrun: 1\ncommit overrun: 0\ndropped events: 0\n')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('lost events', result.stderr)

    def test_wrong_clock_rejected(self):
        result = self.run_probe(fixture().replace('trace_clock: mono', 'trace_clock: local'))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('trace_clock', result.stderr)

    def test_sequence_gap_is_measured_not_hidden(self):
        trace = fixture().replace('sequence = 102', 'sequence = 103')
        trace = trace.replace('sequence = 101', 'sequence = 102')
        result = self.run_probe(trace)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)['sequence_gaps'], 1)

    def test_gap_window_keeps_irq_context_without_claiming_causality(self):
        trace = fixture().replace('sequence = 102', 'sequence = 103')
        trace += event('irq_handler_entry', 1_020_000, 'irq=83 name=cif', 0, 0)
        trace += event('irq_handler_exit', 1_020_050, 'irq=83 ret=handled', 0, 0)
        result = self.run_probe(trace)
        self.assertEqual(result.returncode, 0, result.stderr)
        window = json.loads(result.stdout)['gap_diagnostics']['windows'][0]
        self.assertEqual(window['missing'], 1)
        self.assertEqual(window['observation'], 'sequence_gap_at_dequeue')
        self.assertEqual(window['irq_entries'], [{'irq': 83, 'count': 1}])
        self.assertAlmostEqual(window['completion_interval_ms'], 16.667)

    def test_unknown_period_does_not_hide_sequence_gap(self):
        trace = ''.join(fixture().splitlines(True)[:13])
        trace = trace.replace('987667054', '971000054').replace('987667000', '971000000')
        trace = trace.replace('sequence = 101', 'sequence = 102')
        result = self.run_probe(trace)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)['gap_diagnostics']
        self.assertIsNone(report['estimated_period_ms'])
        self.assertEqual(report['anomalies'], 1)
        self.assertEqual(report['windows'][0]['missing'], 1)

    def test_completed_frame_waiting_for_dequeue_is_distinguished(self):
        trace = fixture().replace('1.033434:', '1.133434:')
        trace = trace.replace('1.033437:', '1.133437:').replace('1.037334:', '1.137334:')
        result = self.run_probe(trace)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report['sequence_gaps'], 0)
        window = report['gap_diagnostics']['windows'][0]
        self.assertEqual(window['observation'], 'completion_to_dequeue_delay')
        self.assertAlmostEqual(window['completion_interval_ms'], 16.667)
        self.assertAlmostEqual(window['done_to_ioctl_ms'], 100.103)

    def test_gap_diagnostics_are_bounded_without_hiding_total(self):
        trace = '# trace_clock: mono\n'
        for i in range(70):
            done = 1_000_000 + i * 16_667
            stamp = (done - 29_000) * 1000
            common = f'owner = abc, index = 0, timestamp = {stamp}'
            trace += event('vb2_buf_done', done, common, 0)
            trace += event('vb2_dqbuf', done + 100, common)
            trace += event('v4l2_dqbuf', done + 103,
                           f'minor = 51, index = 0, timestamp = {stamp}, '
                           f'flags = TIMESTAMP_MONOTONIC, sequence = {100 + 2 * i}')
            trace += event('v4l2_qbuf', done + 4000, 'minor = 51, index = 0', 532)
        result = self.run_probe(trace)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)['gap_diagnostics']
        self.assertEqual(report['anomalies'], 69)
        self.assertEqual(len(report['windows']), 64)
        self.assertEqual(report['truncated'], 5)

    def test_isp_segments_sum_to_the_existing_timestamp_age(self):
        result = self.run_probe(stage_fixture())
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        stage = report['isp_stages']
        self.assertEqual(stage['complete_frames'], 3)
        self.assertAlmostEqual(stage['raw_fifo_wait']['p99_ms'], 0.050)
        self.assertAlmostEqual(stage['kick_to_mi_complete']['p99_ms'], 12.700)
        self.assertAlmostEqual(stage['tasklet_wait']['p99_ms'], 0.030)
        parts = [v['p50_ms'] for v in stage.values() if isinstance(v, dict)]
        self.assertAlmostEqual(sum(parts), report['buffer_timestamp_to_ioctl_dq']['p50_ms'])

    def test_repeated_isp_pass_rejected(self):
        trace = stage_fixture()
        duplicate = next(line for line in trace.splitlines(True)
                         if 'stage=readback_kick' in line and 'sequence=100' in line)
        result = self.run_probe(trace + duplicate)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Repeated ISP stage', result.stderr)

    def test_missing_middle_isp_stage_rejected(self):
        trace = ''.join(line for line in stage_fixture().splitlines(True)
                        if not ('stage=tasklet_run' in line and 'sequence=101' in line))
        result = self.run_probe(trace)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('ISP stage missing inside', result.stderr)

    def test_missing_leading_raw_event_is_counted(self):
        trace = ''.join(line for line in stage_fixture().splitlines(True)
                        if not ('stage=raw_queued' in line and 'sequence=100' in line))
        result = self.run_probe(trace)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)['isp_stages']['boundary_incomplete_frames'], 1)

    def test_wrong_stage_order_rejected(self):
        trace = stage_fixture().replace('0.987200:', '1.000200:')
        result = self.run_probe(trace)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('stage order', result.stderr)

    def test_ambiguous_output_stream_rejected(self):
        trace = stage_fixture()
        duplicate = next(line for line in trace.splitlines(True)
                         if 'stage=mi_complete' in line and 'sequence=100' in line)
        result = self.run_probe(trace + duplicate.replace('dev=2', 'dev=3'))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Ambiguous ISP output', result.stderr)


if __name__ == '__main__':
    unittest.main()
