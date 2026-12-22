"""Synthetic unit tests only, never physical acceptance evidence."""
import runpy
import tempfile
import unittest
from pathlib import Path
m=runpy.run_path(str(Path(__file__).resolve().parents[2]/'bsp/platform/g4-physical.py'))
class TestPhysical(unittest.TestCase):
 def test_bounds(self):
    with tempfile.TemporaryDirectory() as d:
        p=Path(d)/'x.csv'
        header=','.join(m['FIELDS'])+'\n'
        def dataset(rows):p.write_text(header+'\n'.join(rows)+'\n')
        dataset(['1,0,5,290,325','2,1000,1005,1298,1333'])
        # Point P95 298 but uncertainty can exceed the LAN limit.
        self.assertFalse(m['metrics'](p,'lan',2,2)['within_bounds'])
        w=m['metrics'](p,'wan',2,2)
        self.assertTrue(w['within_bounds']); self.assertEqual(w['av_abs_max_ms'],30)
        for rows in (['1,0,0,20,20','3,30,30,50,50'],['1,1,1,,2'],['1,1,1,0,3']):
            dataset(rows)
            with self.assertRaises(ValueError):m['metrics'](p,'lan',1,2)
if __name__=='__main__':unittest.main()
