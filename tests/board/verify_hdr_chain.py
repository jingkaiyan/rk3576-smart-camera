"""Check HDR readback chain from K7 metadata captured during one stream."""
import argparse
import json
from pathlib import Path
import re


def numbers(pattern, text):
    match = re.search(pattern, text, re.MULTILINE)
    if match is None:
        raise ValueError("Missing diagnostic line: " + pattern)
    return tuple(map(int, match.groups()))


def verify(root, exposures):
    sensor = (root / "sensor.txt").read_text()
    board = (root / "board.txt").read_text()
    mode, fps_num, fps_den = numbers(r"^hdr=(\d+) fps=(\d+)/(\d+)$", sensor)
    clock, = numbers(r"^\s*clk_mipi_cameraout_m2\s+\d+\s+\d+\s+\d+\s+(\d+)", board)
    vc = sorted(map(int, re.findall(r"^channel=\d+ vc=(\d+) ", sensor, re.MULTILINE)))
    stream = []
    for side in ("before", "after"):
        cif = (root / f"cif-{side}.txt").read_text()
        isp = (root / f"isp-{side}.txt").read_text()
        lanes, = numbers(r"^\s*lanes:(\d+)", cif)
        dma = numbers(r"frame dma end:\s*(\d+)\s+(\d+)\s+(\d+)\s+(\d+)", cif)
        cif_error, = numbers(r"all err count:\s*(\d+)", cif)
        frames, lost = numbers(r"^Output\s+rkisp_mainpath.*?\(frame:(\d+).*?frameloss:(\d+)", isp)
        nv12_4k = bool(re.search(r"^Output\s+rkisp_mainpath\s+Format:NV12\s+Size:3840x2160\b",
                                  isp, re.M))
        irq, = numbers(r"^Interrupt\s+Cnt:\d+ ErrCnt:(\d+)", isp)
        readback, = numbers(r"^Isp offline mode:frame(\d+)", isp)
        stream.append(dict(lanes=lanes, dma=dma, frames=frames, errors=(cif_error, irq, lost),
                           readback=readback, nv12_4k=nv12_4k,
                           merge=bool(re.search(r"^HDRMGE\s+ON\(", isp, re.M)),
                           drc=bool(re.search(r"^HDRDRC\s+ON\(", isp, re.M))))
    before, after = stream
    delta = [b-a for a, b in zip(before["dma"], after["dma"])]
    active_delta = delta[:exposures]
    # VC completions are counted independently. A group in flight at each
    # sample boundary can contribute up to two frames of difference.
    vc_delta_spread = max(active_delta) - min(active_delta)
    checks = {
        "sensor_mode": mode == {1: 0, 2: 5, 3: 6}[exposures],
        "sensor_clock": clock == (24_000_000 if exposures == 1 else 37_125_000),
        "nominal_sensor_fps": fps_num == fps_den * {1: 60, 2: 30, 3: 20}[exposures] and fps_den > 0,
        "virtual_channels": vc == list(range(exposures)),
        "four_lanes": all(sample["lanes"] == 4 for sample in stream),
        "cif_completed_exposures": all(x > 0 for x in active_delta) and not any(delta[exposures:]),
        "cif_exposure_balance": vc_delta_spread <= 2,
        "isp_readback_mode": all(sample["readback"] == exposures for sample in stream),
        "isp_merge": all(sample["merge"] == (exposures > 1) for sample in stream),
        "nv12_output_progress": all(sample["nv12_4k"] for sample in stream)
        and after["frames"] > before["frames"],
        "no_error_increase": after["errors"] == before["errors"],
    }
    return dict(expected_exposures=exposures, sensor_hdr=mode, sensor_xvclk=clock,
                sensor_virtual_channels=vc, cif_dma_delta=delta,
                cif_vc_delta_spread=vc_delta_spread, isp_before=before,
                isp_after=after, checks=checks, passed=all(checks.values()))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("evidence", type=Path)
    parser.add_argument("--exposures", type=int, choices=(1, 2, 3), required=True)
    args = parser.parse_args()
    result = verify(args.evidence, args.exposures)
    print(json.dumps(result, indent=2))
    raise SystemExit(0 if result["passed"] else 1)
