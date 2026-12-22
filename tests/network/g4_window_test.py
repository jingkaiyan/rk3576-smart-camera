"""Exercise the offline G4 log join without camera data."""
import contextlib
import io
from pathlib import Path
import runpy
from tempfile import TemporaryDirectory
import unittest

summarize = runpy.run_path(str(Path(__file__).resolve().parents[2] /
                              'bsp/platform/g4-window.py'))['summarize']


class WindowTest(unittest.TestCase):
    def test_isolation_and_ambiguous_pts(self):
        with TemporaryDirectory() as folder:
            p = Path(folder) / 'test'
            p.with_suffix('.skew').write_text('10 2')
            p.with_suffix('.times').write_text('1704067201\n1704067202\n1704067203\n1704067204\n')
            board, app = [], []
            for i in range(5):
                start = 1704067200000 + i * 1000
                board.append(f'g4_video pts90={i} wall_us={start*1000}\n')
                app.append(f'01-01 08:00:0{i}.110 tag : fps=60 avUs=-7000 pts90={i} '
                           f'wall={start+110} monoNs=10 releaseNs=10\n')
            board.append(board[1])
            p.with_suffix('.board').write_text(''.join(board))
            p.with_suffix('.app').write_text(''.join(app))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                summarize(str(p))
            self.assertIn('short incomplete', out.getvalue())
            self.assertIn('all 4 100.0 100.0 2000.0 60 7.0 7.0', out.getvalue())
            p.with_suffix('.times').write_text('1704067201\n')
            with self.assertRaises(ValueError):
                summarize(str(p))


if __name__ == '__main__':
    unittest.main()
