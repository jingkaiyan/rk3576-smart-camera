"""Prevent legacy production codecs and live transport from returning."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
class StreamContract(unittest.TestCase):
    def test_application_sources(self):
        files = [ROOT/'CMakeLists.txt', *(ROOT/'android/app/src').rglob('*.java')]
        for name in ('qt_media_test_receiver.hpp', 'qt_shared_fault_test.cpp',
                     'qt_publish_recording_test.cpp', 'qt_concurrent_soak_test.cpp'):
            files.append(ROOT/'tests/display'/name)
        for glob in ('src/*/*.cpp','src/*/*.hpp','src/*/*.qml','server/stream-gateway/*.py'):
            files.extend(ROOT.glob(glob))
        for path in files:
            with self.subTest(file=path.name):
                match = re.search(r'h\.?264|x264enc|rtmp2(?:src|sink)|flv(?:de)?mux|StreamProtocol::Rtmp|video/avc|org\.webrtc|webrtcbin|wheps?://|whips?://',path.read_text(),re.I)
                self.assertIsNone(match)
    def test_retired_features(self):
        paths = ['Makefile','CMakeLists.txt','android/build.sh','android/app/build.gradle',
                 'bsp/yocto/e2-source.py','bsp/yocto/fhd60/build-app.sh']
        for pattern in ('src/*/*.cpp','src/*/*.hpp','src/*/*.qml','android/app/src/**/*.java'):
            paths.extend(ROOT.glob(pattern))
        forbidden = re.compile(r'(?<![a-z])(asr|tts)(?![a-z])|sherpa.onnx|sensevoice|qtwebbridge|qt_web_bridge|browser_session|org\.webrtc|webrtcbin',re.I)
        for path in paths:
            with self.subTest(path=str(path)):
                self.assertIsNone(forbidden.search((ROOT/path).read_text()))
        for name in ('srt_direct','srt_control','srt_link'):
            self.assertIn(name,(ROOT/'bsp/yocto/e2-source.py').read_text())

    def test_streams(self):
        for name in ('src/encoder/shared_video_encoder.cpp','src/camera/camera_substreams.cpp'):
            self.assertIn('mpph265enc',(ROOT/name).read_text())
        self.assertIn('h265parse',(ROOT/'src/recording/event_recording.cpp').read_text())
        self.assertIn('srt_to_rtmp off;', (ROOT/'config/srs/camera.conf').read_text())
        self.assertNotIn('rtc_server', (ROOT/'config/srs/camera.conf').read_text())
        self.assertIn('srtdroid',(ROOT/'android/app/build.gradle').read_text())
        self.assertNotIn('webrtc',(ROOT/'android/app/build.gradle').read_text().lower())

if __name__ == '__main__':
    unittest.main()
