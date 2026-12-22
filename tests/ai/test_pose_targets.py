import sys
from pathlib import Path
import tempfile
import unittest

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).parents[2] / "tools/pose3d"))
from pose_targets import make_targets, transform_for


class PoseTargetsTest(unittest.TestCase):
    def test_rounded_resize_round_trip(self):
        t = transform_for((640, 480), (13, 21, 301, 199), (256, 256))
        for point in [(13, 21), (163.2, 101.7), (313, 219)]:
            np.testing.assert_allclose(t.inverse(t.forward(point)), point, atol=1e-10)

    def test_pixel_centres(self):
        t = transform_for((8, 4), (0, 0, 8, 4), (4, 4))
        np.testing.assert_allclose(t.forward((.5, .5)), (0, 1))

    def test_crop_bounds(self):
        with self.assertRaises(ValueError):
            transform_for((640, 480), (600, 0, 100, 100), (256, 256))

    def test_targets_and_padding(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "rgb.png"
            Image.new("RGB", (8, 4), (20, 40, 60)).save(path)
            label = {"rgb": str(path), "width": 8, "height": 4,
                     "projections": [
                         {"index": 0, "pixel": [3.5, 1.5], "depth_m": 1, "visible": None},
                         {"index": 1, "pixel": [9, 1], "depth_m": 1, "visible": None},
                         {"index": 2, "pixel": None, "depth_m": -1, "visible": None}]}
            image, heat, weights, coords, t = make_targets(
                label, (0, 0, 8, 4), (8, 8), (8, 8), 1)
            self.assertEqual(image.shape, (8, 8, 3))
            np.testing.assert_array_equal(image[0, 0], [114, 114, 114])
            np.testing.assert_array_equal(image[2, 0], [20, 40, 60])
            np.testing.assert_array_equal(weights, [1, 0, 0])
            np.testing.assert_allclose(coords[0], [3.5, 3.5])
            self.assertEqual(heat.dtype, np.float32)
            self.assertEqual(float(heat[1:].sum()), 0)
            self.assertAlmostEqual(float(heat[0, 3, 3]), np.exp(-.25), places=6)
            self.assertTrue(np.isnan(coords[1:]).all())
            np.testing.assert_allclose(t.inverse(coords[0]), [3.5, 1.5])


if __name__ == "__main__":
    unittest.main()
