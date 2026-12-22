import json
from pathlib import Path
import sys
import tempfile
import unittest
from PIL import Image

sys.path.insert(0, str(Path(__file__).parents[2] / "tools/pose3d"))
import bop_prepare as bop
from bop_split import build_manifest
from bop_preview import render


class BopLabelsTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.scene = Path(self.temp.name)
        (self.scene / "rgb").mkdir()
        Image.new("RGB", (640, 480), (30, 60, 90)).save(self.scene / "rgb/000007.png")
        self.models = self.scene / "models_info.json"
        self.write("models_info.json", {"1": {"min_x": 0, "min_y": 0, "min_z": 0,
                                              "size_x": 100, "size_y": 200, "size_z": 300}})
        self.write("scene_camera.json", {"7": {"cam_K": [1000, 0, 320, 0, 900, 240, 0, 0, 1]}})
        self.gt = {"obj_id": 1, "cam_R_m2c": [1, 0, 0, 0, 1, 0, 0, 0, 1],
                   "cam_t_m2c": [100, 200, 1000]}
        self.write("scene_gt.json", {"7": [self.gt]})

    def write(self, name, data):
        (self.scene / name).write_text(json.dumps(data))

    def prepare(self, instance=0):
        return bop.prepare(self.scene, self.models, 7, instance, 640, 480)

    def test_units_and_analytic_projection(self):
        result = self.prepare()
        self.assertEqual(result["translation_m"], [0.1, 0.2, 1])
        self.assertEqual(result["keypoints_m"][-1], [0.1, 0.2, 0.3])
        self.assertEqual(result["projections"][0]["pixel"], [420, 420])
        self.assertAlmostEqual(result["projections"][-1]["pixel"][0], 320 + 200 / 1.3)
        self.assertIsNone(result["projections"][0]["visible"])
        self.assertTrue(result["dimensions_verified"])

    def test_dimension_mismatch(self):
        with self.assertRaisesRegex(ValueError, "dimensions"):
            bop.prepare(self.scene, self.models, 7, 0, 320, 240)

    def test_corrupt_rgb(self):
        (self.scene / "rgb/000007.png").write_bytes(b"not an image")
        with self.assertRaises(OSError):
            self.prepare()

    def test_grayscale_not_silently_converted(self):
        Image.new("L", (640, 480)).save(self.scene / "rgb/000007.png")
        with self.assertRaisesRegex(ValueError, "RGB"):
            self.prepare()

    def test_rotation_direction_and_multiple_instances(self):
        rotated = dict(self.gt, cam_R_m2c=[0, -1, 0, 1, 0, 0, 0, 0, 1])
        self.write("scene_gt.json", {"7": [self.gt, rotated]})
        result = self.prepare(1)
        # Corner 2 = (0, .2, 0), rotated into (-.2, 0, 0).
        self.assertAlmostEqual(result["projections"][2]["pixel"][0], 220)
        self.assertAlmostEqual(result["projections"][2]["pixel"][1], 420)

    def test_per_image_intrinsics(self):
        self.write("scene_camera.json", {"7": {"cam_K": [500, 0, 10, 0, 500, 20, 0, 0, 1]}})
        self.assertEqual(self.prepare()["projections"][0]["pixel"], [60, 120])

    def test_behind_camera_has_no_pixel(self):
        self.gt["cam_t_m2c"] = [0, 0, -1000]
        self.write("scene_gt.json", {"7": [self.gt]})
        self.assertTrue(all(x["pixel"] is None for x in self.prepare()["projections"]))

    def test_reflection_is_not_rotation(self):
        self.gt["cam_R_m2c"] = [-1, 0, 0, 0, 1, 0, 0, 0, 1]
        self.write("scene_gt.json", {"7": [self.gt]})
        with self.assertRaises(ValueError):
            self.prepare()

    def test_missing_rgb_rejected(self):
        (self.scene / "rgb/000007.png").unlink()
        with self.assertRaises(FileNotFoundError):
            self.prepare()

    def test_preview_marks_truth_without_changing_source(self):
        source = self.scene / "rgb/000007.png"
        before = source.read_bytes()
        output = self.scene / "preview.png"
        render(self.prepare(), output)
        with Image.open(output) as image:
            self.assertEqual(image.size, (640, 480))
            self.assertNotEqual(image.getpixel((420, 420)), (30, 60, 90))
        self.assertEqual(source.read_bytes(), before)
        with self.assertRaises(FileExistsError):
            render(self.prepare(), output)

    def test_preview_rejects_changed_dimensions(self):
        label = self.prepare()
        Image.new("RGB", (320, 240)).save(self.scene / "rgb/000007.png")
        with self.assertRaisesRegex(ValueError, "dimensions"):
            render(label, self.scene / "preview.png")


class SceneSplitTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.groups = {}
        for index, name in enumerate(("train", "validation", "test")):
            scene = Path(self.temp.name) / name
            (scene / "rgb").mkdir(parents=True)
            Image.new("RGB", (32, 24), (index * 70, 40, 80)).save(scene / "rgb/000000.png")
            (scene / "scene_camera.json").write_text(json.dumps({"0": {"cam_K": [1]}}))
            (scene / "scene_gt.json").write_text(json.dumps({"0": [{"obj_id": 1}]}))
            self.groups[name] = [str(scene)]

    def test_deterministic_manifest_and_hashes(self):
        result = build_manifest(self.groups)
        self.assertEqual(result, build_manifest(self.groups))
        frame = result["groups"]["train"][0]["frames"][0]
        self.assertEqual((frame["width"], frame["height"]), (32, 24))
        self.assertEqual(len(frame["sha256"]), 64)

    def test_scene_overlap(self):
        self.groups["test"] = self.groups["train"]
        with self.assertRaisesRegex(ValueError, "Scene reused"):
            build_manifest(self.groups)

    def test_identical_images_across_scenes(self):
        source = Path(self.groups["train"][0]) / "rgb/000000.png"
        target = Path(self.groups["test"][0]) / "rgb/000000.png"
        target.write_bytes(source.read_bytes())
        with self.assertRaisesRegex(ValueError, "Identical RGB"):
            build_manifest(self.groups)

    def test_missing_per_image_camera(self):
        (Path(self.groups["train"][0]) / "scene_camera.json").write_text("{}")
        with self.assertRaisesRegex(ValueError, "per-image camera"):
            build_manifest(self.groups)


if __name__ == "__main__":
    unittest.main()
