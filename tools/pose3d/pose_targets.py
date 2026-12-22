"""Crop/letterbox and projected-keypoint targets; no visibility supervision."""

from dataclasses import asdict, dataclass
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image


@dataclass(frozen=True)
class ImageTransform:
    x: int
    y: int
    crop_width: int
    crop_height: int
    input_width: int
    input_height: int
    resized_width: int
    resized_height: int
    pad_x: int
    pad_y: int

    def forward(self, point):
        # PIL resize uses pixel centres. Use actual rounded dimensions per axis.
        sx = self.resized_width / self.crop_width
        sy = self.resized_height / self.crop_height
        return (
            (point[0] - self.x + 0.5) * sx - 0.5 + self.pad_x,
            (point[1] - self.y + 0.5) * sy - 0.5 + self.pad_y,
        )

    def inverse(self, point):
        return (
            (point[0] - self.pad_x + 0.5) * self.crop_width / self.resized_width
            - 0.5
            + self.x,
            (point[1] - self.pad_y + 0.5) * self.crop_height / self.resized_height
            - 0.5
            + self.y,
        )


def transform_for(image_size, crop, input_size):
    x, y, width, height = crop
    iw, ih = input_size
    if min(width, height, iw, ih) <= 0 or x < 0 or y < 0:
        raise ValueError("Invalid crop or input size")
    if x + width > image_size[0] or y + height > image_size[1]:
        raise ValueError("Crop extends outside the image; clip explicitly first")
    scale = min(iw / width, ih / height)
    rw, rh = max(1, round(width * scale)), max(1, round(height * scale))
    return ImageTransform(
        x, y, width, height, iw, ih, rw, rh, (iw - rw) // 2, (ih - rh) // 2
    )


def make_targets(label, crop, input_size=(256, 256), heatmap_size=(64, 64), sigma=1.5):
    hw, hh = heatmap_size
    if min(hw, hh) <= 0 or not np.isfinite(sigma) or sigma <= 0:
        raise ValueError("Invalid heatmap size or sigma")
    transform = transform_for((label["width"], label["height"]), crop, input_size)
    with Image.open(label["rgb"]) as source:
        source.load()
        if source.mode != "RGB" or source.size != (label["width"], label["height"]):
            raise ValueError("RGB input changed after label preparation")
        if source.getexif().get(274, 1) != 1:
            raise ValueError("Unexpected EXIF rotation")
        patch = source.crop(
            (
                transform.x,
                transform.y,
                transform.x + transform.crop_width,
                transform.y + transform.crop_height,
            )
        )
        patch = patch.resize(
            (transform.resized_width, transform.resized_height), Image.BILINEAR
        )
        image = Image.new("RGB", input_size, (114, 114, 114))
        image.paste(patch, (transform.pad_x, transform.pad_y))
    points = label["projections"]
    if [p["index"] for p in points] != list(range(len(points))):
        raise ValueError("Keypoint channels must preserve object-point order")
    heatmaps = np.zeros((len(points), hh, hw), dtype=np.float32)
    weights = np.zeros(len(points), dtype=np.float32)
    coordinates = np.full((len(points), 2), np.nan, dtype=np.float32)
    yy, xx = np.mgrid[:hh, :hw]
    for channel, point in enumerate(points):
        pixel = point["pixel"]
        if pixel is None or point["depth_m"] <= 0:
            continue
        if not np.isfinite(pixel).all():
            raise ValueError("Nonfinite projected keypoint")
        x, y = pixel
        if not (crop[0] <= x < crop[0] + crop[2] and crop[1] <= y < crop[1] + crop[3]):
            continue
        u, v = transform.forward(pixel)
        hx = (u + 0.5) * hw / input_size[0] - 0.5
        hy = (v + 0.5) * hh / input_size[1] - 0.5
        coordinates[channel] = (hx, hy)
        heatmaps[channel] = np.exp(-((xx - hx) ** 2 + (yy - hy) ** 2) / (2 * sigma**2))
        # A geometric loss mask, not probability or occlusion visibility.
        weights[channel] = 1
    return np.asarray(image), heatmaps, weights, coordinates, transform


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--label", type=Path, required=True)
    parser.add_argument(
        "--crop", nargs=4, type=int, required=True, metavar=("X", "Y", "W", "H")
    )
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    label = json.loads(args.label.read_text())
    image, heatmaps, weights, coordinates, transform = make_targets(label, args.crop)
    metadata = {
        "schema": 1,
        "transform": asdict(transform),
        "rgb": "uint8 HWC; no normalization yet",
        "heatmaps": "float32 KHW",
        "sigma_heatmap_px": 1.5,
        "visibility_supervision": False,
        "coordinate_rule": "pixel-centre resize using rounded output dimensions",
        "label": str(args.label.resolve()),
        "source": label["source"],
    }
    with args.output.open("xb") as stream:
        np.savez_compressed(
            stream,
            rgb=image,
            heatmaps=heatmaps,
            loss_weights=weights,
            heatmap_coordinates=coordinates,
            metadata=json.dumps(metadata),
        )


if __name__ == "__main__":
    main()
