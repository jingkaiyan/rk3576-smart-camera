from pathlib import Path
from tempfile import TemporaryDirectory
import subprocess, unittest

class Admission(unittest.TestCase):
    def test_roles(self):
        script=(Path(__file__).resolve().parents[2]/'config/k7-camera-start.sh').read_text()
        with TemporaryDirectory() as tmp:
            for status in [0,1]:
                for name,cmd in [('display_setup',f'exit {status}'),('dma_session','echo "$@"')]:
                    file=Path(tmp)/name
                    file.write_text('#!/bin/sh\n'+cmd+'\n')
                    file.chmod(0o700)
                out=subprocess.check_output(['sh','-c',script.replace('/opt/rk3576/bin',tmp)],text=True)
                self.assertIn('dma_capture_service',out)
                self.assertIn('stream_service publish',out)
                self.assertNotIn('video_ui',out)
                self.assertIn('monitor_service vision',out)
                self.assertEqual(out.count('--consumer'),2)

if __name__=='__main__': unittest.main()
