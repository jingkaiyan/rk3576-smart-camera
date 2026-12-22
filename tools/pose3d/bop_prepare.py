"""Prepare one BOP RGB instance; offline label generation, not model inference."""

import argparse
import itertools
import json
import math
from pathlib import Path
from PIL import Image


def rgb_dimensions(path):
    """Decode pixels without rotating or resizing the calibrated image."""
    with Image.open(path) as image:
        if image.getexif().get(274, 1) != 1:
            raise ValueError("EXIF rotation requires an explicit camera transform")
        image.load()
        if image.mode != "RGB":
            raise ValueError("Expected an RGB image")
        return image.size


def read_json(path):
    return json.loads(Path(path).read_text())


def vector(values, count, name):
    if len(values) != count or not all(math.isfinite(x) for x in values):
        raise ValueError(f"Invalid {name}")
    return list(values)


def prepare(scene, models_info, image_id, instance, width, height, reader=read_json):
    """Use per-image K and object-to-camera pose; caller supplies RGB dimensions."""
    scene = Path(scene)
    if min(width, height) <= 0 or image_id < 0 or instance < 0:
        raise ValueError("Invalid image dimensions or instance index")
    key = str(image_id)
    camera = reader(scene / "scene_camera.json")[key]
    gt = reader(scene / "scene_gt.json")[key][instance]
    k = vector(camera["cam_K"], 9, "camera matrix")
    if k[0] <= 0 or k[4] <= 0 or k[6:] != [0, 0, 1]:
        raise ValueError("Expected a pinhole intrinsic matrix")
    r = vector(gt["cam_R_m2c"], 9, "rotation")
    rows = [r[i : i + 3] for i in (0, 3, 6)]
    for a in range(3):
        for b in range(3):
            dot = sum(rows[a][i] * rows[b][i] for i in range(3))
            if abs(dot - (1 if a == b else 0)) > 1e-4:
                raise ValueError("Rotation is not orthonormal")
    determinant = (
        r[0] * (r[4] * r[8] - r[5] * r[7])
        - r[1] * (r[3] * r[8] - r[5] * r[6])
        + r[2] * (r[3] * r[7] - r[4] * r[6])
    )
    if abs(determinant - 1) > 1e-4:
        raise ValueError("Rotation must be right-handed")
    t = [x / 1000 for x in vector(gt["cam_t_m2c"], 3, "translation")]
    model = reader(models_info)[str(gt["obj_id"])]
    minimum = [model["min_" + a] for a in "xyz"]
    size = [model["size_" + a] for a in "xyz"]
    vector(minimum + size, 6, "model bounds")
    if min(size) <= 0:
        raise ValueError("Model bounds must have positive volume")
    corners = []
    for bits in itertools.product((0, 1), repeat=3):
        corners.append([(minimum[i] + bits[i] * size[i]) / 1000 for i in range(3)])
    points = []
    for index, point in enumerate(corners):
        pc = [sum(rows[a][b] * point[b] for b in range(3)) + t[a] for a in range(3)]
        pixel = None
        if pc[2] > 0:
            q = [sum(k[a * 3 + b] * pc[b] for b in range(3)) for a in range(3)]
            pixel = [q[0] / q[2], q[1] / q[2]]
        inside = pixel is not None and 0 <= pixel[0] < width and 0 <= pixel[1] < height
        points.append(
            {
                "index": index,
                "pixel": pixel,
                "depth_m": pc[2],
                "inside_image": inside,
                "visible": None,
            }
        )
    image = next(
        (
            scene / "rgb" / f"{image_id:06d}{ext}"
            for ext in (".png", ".jpg", ".jpeg")
            if (scene / "rgb" / f"{image_id:06d}{ext}").is_file()
        ),
        None,
    )
    if image is None:
        raise FileNotFoundError("RGB image not found")
    if rgb_dimensions(image) != (width, height):
        raise ValueError("Decoded RGB dimensions differ from camera input dimensions")
    info_path = scene / "scene_gt_info.json"
    info = reader(info_path)[key][instance] if info_path.exists() else {}
    return {
        "schema": 1,
        "source": "bop_ground_truth",
        "inference": False,
        "scene": str(scene.resolve()),
        "image_id": image_id,
        "instance": instance,
        "rgb": str(image.resolve()),
        "width": width,
        "height": height,
        "dimensions_verified": True,
        "cam_K": k,
        "distortion": "dataset_pinhole",
        "object_id": gt["obj_id"],
        "unit": "m",
        "transform": "Pc=R*Po+t",
        "rotation_row_major": r,
        "translation_m": t,
        "keypoint_definition": "model_aabb_corners_xyz_binary_order",
        "keypoints_m": corners,
        "projections": points,
        "instance_visibility_fraction": info.get("visib_fract"),
        "visible_mask": str(
            scene / "mask_visib" / f"{image_id:06d}_{instance:06d}.png"
        ),
        "symmetries_discrete": model.get("symmetries_discrete", []),
        "symmetries_continuous": model.get("symmetries_continuous", []),
        "symmetry_metadata_unit": "BOP_original_mm",
        "note": "Virtual box corners are not surface visibility labels; no confidence target.",
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scene", type=Path, required=True)
    parser.add_argument("--models-info", type=Path, required=True)
    parser.add_argument("--image-id", type=int, required=True)
    parser.add_argument("--instance", type=int, default=0)
    parser.add_argument("--width", type=int, required=True)
    parser.add_argument("--height", type=int, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    result = prepare(
        args.scene,
        args.models_info,
        args.image_id,
        args.instance,
        args.width,
        args.height,
    )
    # Do not silently replace a previous dataset annotation.
    with args.output.open("x") as stream:
        json.dump(result, stream, indent=2, allow_nan=False)
        stream.write("\n")


if __name__ == "__main__":
    main()
