"""Freeze explicit scene-level BOP splits without copying images or downloading data."""

import argparse
import hashlib
import json
from pathlib import Path

from bop_prepare import read_json, rgb_dimensions


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def build_manifest(groups):
    """Caller chooses scenes; never randomly split neighbouring video frames."""
    splits = ("train", "validation", "test")
    if set(groups) != set(splits) or not all(groups[s] for s in splits):
        raise ValueError("Provide nonempty train, validation and test scene lists")
    seen_scenes, seen_images = set(), {}
    result = {"schema": 1, "split_unit": "scene", "groups": {}}
    for split in splits:
        scenes = []
        for name in groups[split]:
            scene = Path(name).resolve(strict=True)
            if scene in seen_scenes:
                raise ValueError("Scene reused across entries or splits")
            seen_scenes.add(scene)
            camera_path = scene / "scene_camera.json"
            gt_path = scene / "scene_gt.json"
            cameras, poses = read_json(camera_path), read_json(gt_path)
            frames = []
            for key in sorted(poses, key=int):
                if key not in cameras:
                    raise ValueError("Ground-truth frame has no per-image camera")
                candidates = [
                    scene / "rgb" / f"{int(key):06d}{ext}"
                    for ext in (".png", ".jpg", ".jpeg")
                ]
                images = [f for f in candidates if f.is_file()]
                if len(images) != 1:
                    raise ValueError(
                        "Expected exactly one RGB file for each labelled frame"
                    )
                image = images[0]
                width, height = rgb_dimensions(image)
                sha = digest(image)
                previous_split = seen_images.get(sha)
                if previous_split is not None and previous_split != split:
                    raise ValueError("Identical RGB bytes appear across splits")
                seen_images[sha] = split
                frames.append(
                    {
                        "image_id": int(key),
                        "rgb": str(image),
                        "sha256": sha,
                        "width": width,
                        "height": height,
                        "instances": len(poses[key]),
                    }
                )
            if not frames:
                raise ValueError("Scene has no labelled frames")
            scenes.append(
                {
                    "scene": str(scene),
                    "camera_sha256": digest(camera_path),
                    "poses_sha256": digest(gt_path),
                    "frames": frames,
                }
            )
        result["groups"][split] = scenes
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--groups",
        type=Path,
        required=True,
        help="JSON mapping train/validation/test to absolute scene directories",
    )
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    groups = read_json(args.groups)
    if any(not Path(path).is_absolute() for paths in groups.values() for path in paths):
        raise ValueError("Scene directories must be absolute")
    manifest = build_manifest(groups)
    with args.output.open("x") as stream:
        json.dump(manifest, stream, indent=2, allow_nan=False)
        stream.write("\n")


if __name__ == "__main__":
    main()
