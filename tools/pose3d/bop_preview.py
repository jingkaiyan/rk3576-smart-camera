"""Draw ground-truth BOP projections for label inspection, not AI detections."""

import argparse
import json
from pathlib import Path

from PIL import Image, ImageDraw


def render(label, output):
    with Image.open(label["rgb"]) as source:
        source.load()
        if source.size != (label["width"], label["height"]):
            raise ValueError("Image dimensions changed after label generation")
        image = source.convert("RGB")
    draw = ImageDraw.Draw(image)
    points = label["projections"]
    if len(points) != 8:
        raise ValueError("Expected the eight AABB corners")
    for i in range(8):
        for bit in (1, 2, 4):
            j = i ^ bit
            a, b = points[i]["pixel"], points[j]["pixel"]
            if i < j and a is not None and b is not None:
                draw.line([tuple(a), tuple(b)], fill=(0, 255, 80), width=2)
        pixel = points[i]["pixel"]
        if pixel is not None:
            x, y = pixel
            draw.ellipse((x - 3, y - 3, x + 3, y + 3), fill=(255, 220, 0))
            draw.text((x + 4, y + 4), str(i), fill="yellow")
    k, r, t = label["cam_K"], label["rotation_row_major"], label["translation_m"]

    def project(point):
        pc = [sum(r[a * 3 + b] * point[b] for b in range(3)) + t[a] for a in range(3)]
        if pc[2] <= 0:
            return None
        q = [sum(k[a * 3 + b] * pc[b] for b in range(3)) for a in range(3)]
        return (q[0] / q[2], q[1] / q[2])

    origin = project([0, 0, 0])
    corners = label["keypoints_m"]
    length = (
        max(max(p[a] for p in corners) - min(p[a] for p in corners) for a in range(3))
        * 0.5
    )
    for axis, color in enumerate(("red", "lime", "blue")):
        point = [0, 0, 0]
        point[axis] = length
        end = project(point)
        if origin is not None and end is not None:
            draw.line([origin, end], fill=color, width=3)
            draw.text(end, "XYZ"[axis], fill=color)
    caption = f"GROUND TRUTH - object {label['object_id']} - not model inference"
    draw.rectangle((0, 0, image.width, 20), fill="black")
    draw.text((5, 4), caption, fill="white")
    # Exclusive output prevents overwriting evidence or an input image.
    with Path(output).open("xb") as stream:
        image.save(stream, format="PNG")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--label", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    render(json.loads(args.label.read_text()), args.output)


if __name__ == "__main__":
    main()
