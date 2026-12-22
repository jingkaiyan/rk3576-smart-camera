"""Deterministic cross-device calibration and unique video PTS checks."""
import contextlib
import io
import runpy
import tempfile
import unittest
from pathlib import Path

JOIN=runpy.run_path(str(Path(__file__).resolve().parents[2]/'bsp/platform/g4-stages.py'))['join']

class StageTest(unittest.TestCase):
    def test_calibrated_boundaries(self):
        with tempfile.TemporaryDirectory() as d:
            p=Path(d)/'run'
            board=[]; app=[]
            for i in range(5):
                us=1000000+i*100000
                pts=90*i
                enc=900*i
                codec=1000000000000+i
                board.extend([f'g4_input enc_pts={enc} seq={i} generation=1 capture_ns={us*1000-4000000} start_ns={us*1000-3000000}',
                              f'g4_output enc_pts={enc} done_ns={us*1000-2000000}',
                              f'g4_mux pts90={pts} enc_pts={enc} mux_ns={us*1000-1000000}',
                              f'g4_video pts90={pts} mono_us={us} wall_us={us}'])
                rx=us*1000+(2000000 if i!=4 else -50000000)
                app.extend([f'stage={stage} codecUs={codec} ns={rx+(j+1)*1000000}' for j,stage in enumerate(('input','decode','present'))])
                frame=f'pts90={pts} mediaUs={i} wall={us//1000} monoNs={us*1000} rxNs={rx}'
                app.append(frame)
                if i==2:app.append(frame)
            def save(ext,lines):
                p.with_suffix(ext).write_text('\n'.join(lines)+'\n')
            save('.board',board);save('.app',app);save('.skew',['1050 0 2 1450 0 2'])
            sink=io.StringIO()
            with contextlib.redirect_stdout(sink):res=JOIN(str(p))
            self.assertEqual([x[1] for x in res],[1,3])
            for why in ('outside_calibration','duplicate_phone_pts','cross_clock_reversal'):
                self.assertIn(why,sink.getvalue())
            for bad in ['1050 0 2 1450','nan 2 1 1400 2 1','1400 0 1 1050 0 1','1050 0 -1 1400 0 1']:
                save('.skew',[bad])
                with self.assertRaises(ValueError):JOIN(str(p))

if __name__=='__main__':unittest.main()

