import json
import unittest

from check_uhd_encoder import qualify


def sample():
    lines = ["sps profile=66 level=52\n"]
    for t in range(1, 621):
        lines.append(f"a1 ms={t*1000} width=3840 height=2160 raw={60*t} in={60*t} "
                     f"out={60*t} au={60*t} pts={t*10**9} bad=0 gaps=0 bytes={3000000*t} "
                     f"keys={2*t} drops=0 rejected=0 errors=0\n")
        if t % 5 == 0:
            lines.extend(["csi over flow:0\n", "ErrCnt:0\n", "rkisp_mainpath frameloss:0\n"])
            for i in (0, 1):
                lines.append(f"{112+i}: {t*30} 0 0 0 0 0 0 0 GICv2 {i}.rkvenc-core\n")
    lines.append(json.dumps(dict(frames=37200, device_frames=37200, delivered=37200,
                                released=37200, credit_skips=0, device_sequence_gaps=0,
                                delivery_sequence_gaps=0, sequence_duplicates=0,
                                sequence_backwards=0, failed=False)))
    return lines


class Acceptance(unittest.TestCase):
    def test_complete(self):
        r = qualify(sample())
        self.assertTrue(r["passed"])
        self.assertEqual(r["fps"], 60)
        self.assertEqual(r["mbps"], 24)

    def test_faults(self):
        for old, new in (("level=52", "level=51"), ("csi over flow:0", "csi over flow:1"),
                         ("ErrCnt:0", "ErrCnt:1"), ("frameloss:0", "frameloss:1"),
                         ('"released": 37200', '"released": 37199'),
                         ('"sequence_duplicates": 0', '"sequence_duplicates": 1'),
                         ("1.rkvenc-core", "unrelated")):
            with self.subTest(old=old):
                lines = [s.replace(old, new) for s in sample()]
                self.assertFalse(qualify(lines)["passed"])

    def test_short_or_missing(self):
        for lines in (sample()[:100], sample()[:-1]):
            with self.assertRaises(ValueError):
                qualify(lines)


if __name__ == "__main__":
    unittest.main()
