"""Build and score fixed-resolution YOLO26 RKNN candidates. No training."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import zipfile

VEHICLES = {1, 2, 3, 5, 7}


def labels(text):
    boxes = []
    for line in text.splitlines():
        category, cx, cy, w, h = map(float, line.split())
        if int(category) in VEHICLES:
            boxes.append(dict(category=int(category), x=cx-w/2, y=cy-h/2, w=w, h=h))
    return boxes


def letterbox(image, size):
    import cv2
    import numpy as np
    h, w = image.shape[:2]
    scale = size / max(w, h)
    cw, ch = round(w * scale), round(h * scale)
    x, y = (size - cw) // 2, (size - ch) // 2
    rgb = np.zeros((size, size, 3), dtype=np.uint8)
    rgb[y:y+ch, x:x+cw] = cv2.resize(image, (cw, ch), interpolation=cv2.INTER_LINEAR)
    return rgb


def prepare(root):
    import cv2
    import numpy as np
    cv2.setNumThreads(1)
    with zipfile.ZipFile(root / "coco128.zip") as archive:
        images = sorted(n for n in archive.namelist()
                        if "/images/" in n and n.lower().endswith(".jpg"))
        records = {}
        for name in images:
            txt = name.replace("/images/", "/labels/").rsplit(".", 1)[0] + ".txt"
            records[name] = labels(archive.read(txt).decode()) if txt in archive.namelist() else []
        positives = [n for n in images if records[n]]
        # Keep an independent set with vehicles and negatives; interleave the
        # ordered positive images instead of using adjacent samples as a block.
        negatives = [n for n in images if not records[n]]
        holdout = set(positives[::2][:22] + negatives[::7][:12])
        assert holdout and set(images) - holdout and not holdout.intersection(set(images)-holdout)
        manifest = []
        for size in (384, 416, 512):
            calibration = root / f"calibration-{size}"
            tensors = root / "fixtures" / str(size)
            calibration.mkdir(exist_ok=True)
            tensors.mkdir(parents=True, exist_ok=True)
            paths = []
            for name in images:
                data = np.frombuffer(archive.read(name), dtype=np.uint8)
                image = cv2.imdecode(data, cv2.IMREAD_COLOR)
                if image is None:
                    raise ValueError(f"Cannot decode {name}")
                frame = letterbox(image, size)
                stem = Path(name).stem
                if name in holdout:
                    cv2.cvtColor(frame, cv2.COLOR_BGR2RGB).tofile(tensors / (stem + ".rgb"))
                    if size == 512:
                        h, w = image.shape[:2]
                        manifest.append(dict(id=stem, aspect=w/h, width=w, height=h,
                                             boxes=records[name]))
                elif size != 512:
                    target = calibration / (stem + ".png")
                    if not cv2.imwrite(str(target), frame):
                        raise RuntimeError(f"Cannot save {target}")
                    paths.append(str(target))
            if size != 512:
                (root / f"calibration-{size}.txt").write_text("\n".join(paths) + "\n")
        (root / "fixtures.json").write_text(json.dumps(manifest, indent=2))
        print(f"{len(images)} files; {len(holdout)} held out; "
              f"{sum(len(r['boxes']) for r in manifest)} vehicle annotations", flush=True)


def build(root, size):
    import onnx
    import torch
    import yaml
    from ultralytics import YOLO
    from rknn.api import RKNN
    torch.set_num_threads(2)
    work = root / str(size)
    work.mkdir(exist_ok=True)
    # Export against a per-size copy, so the exporter does not overwrite another graph.
    pt = work / "model.pt"
    if not pt.exists():
        os.link(root / "yolo26n.pt", pt)
    exported = YOLO(str(pt)).export(format="onnx", imgsz=size, opset=17, simplify=False,
                                    dynamic=False, end2end=True, device="cpu")
    source = work / "heads.onnx"
    model = onnx.shape_inference.infer_shapes(onnx.load(exported))
    onnx.save(model, exported)
    heads = ["/model.23/Sigmoid_output_0", "/model.23/Mul_2_output_0"]
    onnx.utils.extract_model(str(exported), str(source), [model.graph.input[0].name], heads)
    check = onnx.load(source)
    # Static batch one is fixed on input. Some exporters leave it symbolic
    # on the coordinate head after slicing the full graph.
    for item in check.graph.output:
        batch = item.type.tensor_type.shape.dim[0]
        if not batch.HasField("dim_value"):
            batch.dim_value = 1
    onnx.checker.check_model(check)
    onnx.save(check, source)
    shapes = [[dim.dim_value for dim in item.type.tensor_type.shape.dim]
              for item in check.graph.output]
    points = sum((size // stride) ** 2 for stride in (8, 16, 32))
    if shapes != [[1, 80, points], [1, 4, points]]:
        raise ValueError(f"Unexpected detector heads: {shapes}")

    os.chdir(work)
    def require(rc):
        if rc != 0:
            raise RuntimeError(f"RKNN conversion returned {rc}")

    rknn = RKNN(verbose=False)
    try:
        require(rknn.config(target_platform="rk3576", mean_values=[[0, 0, 0]],
                            std_values=[[255, 255, 255]]))
        require(rknn.load_onnx(model=str(source)))
        require(rknn.hybrid_quantization_step1(dataset=str(root / f"calibration-{size}.txt"),
                                              proposal=False))
    finally:
        rknn.release()

    cfg = yaml.safe_load(Path("heads.quantization.cfg").read_text())
    cfg["custom_quantize_layers"] = {
        name: "float16" for name, attr in cfg["quantize_parameters"].items()
        if name.startswith("/model.23/") and attr["dtype"] == "int8"
        and not name.endswith("_int8")
    }
    Path("hybrid.cfg").write_text(yaml.safe_dump(cfg, sort_keys=False))
    rknn = RKNN(verbose=False)
    try:
        require(rknn.hybrid_quantization_step2(model_input="heads.model", data_input="heads.data",
                                               model_quantization_cfg="hybrid.cfg"))
        require(rknn.export_rknn("model.rknn"))
    finally:
        rknn.release()
    print(size, "RKNN sha256", hashlib.sha256(Path("model.rknn").read_bytes()).hexdigest(),
          flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=["prepare", "384", "416"])
    parser.add_argument("work", type=Path)
    args = parser.parse_args()
    root = args.work.resolve()
    if args.action == "prepare":
        prepare(root)
    else:
        build(root, int(args.action))


if __name__ == "__main__":
    main()
