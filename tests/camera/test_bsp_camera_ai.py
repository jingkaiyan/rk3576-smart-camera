"""Validate the display image's model/runtime installation contract."""
import ast
import hashlib
import json
from pathlib import Path
import shutil
import tempfile
import unittest

PROJECT = Path(__file__).resolve().parents[2]
source = ast.parse((PROJECT / 'bsp/platform/build-rootfs.py').read_text())
installer = next(node for node in source.body
                 if isinstance(node, ast.FunctionDef) and node.name == 'install_camera_ai')
namespace = {'Path': Path, 'hashlib': hashlib, 'json': json, 'shutil': shutil}
exec(compile(ast.Module(body=[installer], type_ignores=[]), '<camera-ai-installer>', 'exec'), namespace)
install = namespace['install_camera_ai']


class CameraAiInstallTest(unittest.TestCase):
    def test_release_assets_are_installed_intact(self):
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory)
            install(PROJECT, target)
            pairs = [
                ('third_party/sdk/rknn-2.3.2/lib/librknnrt.so', 'usr/lib/librknnrt.so'),
                ('models/yolo26n-rk3576-mixed-384-head/model.rknn',
                 'opt/rk3576/models/yolo26n-rk3576-mixed-384-head/model.rknn')]
            for original, installed in pairs:
                self.assertEqual((PROJECT / original).read_bytes(), (target / installed).read_bytes())

    def test_corrupt_pair_is_rejected_before_installation(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            runtime = root / 'third_party/sdk/rknn-2.3.2'
            model = root / 'models/yolo26n-rk3576-mixed-384-head'
            (runtime / 'lib').mkdir(parents=True)
            model.mkdir(parents=True)
            (runtime / 'lib/librknnrt.so').write_bytes(b'runtime')
            (runtime / 'provenance.json').write_text(json.dumps(
                {'sha256': hashlib.sha256(b'runtime').hexdigest()}))
            (model / 'model.rknn').write_bytes(b'corrupt')
            (model / 'manifest.json').write_text(json.dumps(
                {'sha256': hashlib.sha256(b'expected').hexdigest()}))
            target = root / 'target'
            with self.assertRaisesRegex(RuntimeError, 'hash mismatch'):
                install(root, target)
            self.assertFalse(target.exists())


if __name__ == '__main__':
    unittest.main()
