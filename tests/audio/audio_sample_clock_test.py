import unittest
from audio_sample_clock import AudioSampleClock


class AudioSampleClockTest(unittest.TestCase):
    def test_capture_chunk_jitter_preserves_samples(self):
        clock = AudioSampleClock()
        timestamps_ms = [0, 42, 128, 170, 256, 298, 341, 426]
        measured = [clock.append(value * 1000000, 2880) for value in timestamps_ms]
        self.assertEqual(measured, [index * 60000000 for index in range(8)])
        self.assertEqual(clock.samples, 8 * 2880)

    def test_missing_packet_rejected(self):
        clock = AudioSampleClock()
        clock.append(0, 2880)
        with self.assertRaises(ValueError):
            clock.append(120000000, 2880)
        self.assertEqual(clock.samples, 2880)

    def test_backward_jump_rejected(self):
        clock = AudioSampleClock()
        clock.append(0, 2880)
        with self.assertRaises(ValueError):
            clock.append(0, 2880)

    def test_nonzero_origin_is_retained(self):
        clock = AudioSampleClock()
        self.assertEqual(clock.append(500000000, 960), 500000000)
        self.assertEqual(clock.append(520000000, 960), 520000000)


if __name__ == '__main__':
    unittest.main()
