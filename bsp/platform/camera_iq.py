"""Install the validated K7 camera profiles into a Buildroot target."""

import json
from pathlib import Path
import shutil


def hdr2_iq(linear):
    calibration = json.loads(linear.read_text())
    normal = next(scene for scene in calibration["main_scene"] if scene["name"] == "normal")
    day = next(scene for scene in normal["sub_scene"] if scene["name"] == "day")
    gamma = day["scene_isp39"]["gamma"]["stAuto"]["sta"]
    curve = gamma["hw_gammaT_outCurve_val"]
    if len(curve) != 49 or curve[0] != 0 or curve[-1] != 4095 or sorted(curve) != curve:
        raise ValueError("Unexpected IMX415 gamma curve")
    gamma["hw_gammaT_outCurve_val"] = [round(4095 * (v / 4095) ** 0.90) for v in curve]
    return json.dumps(calibration, ensure_ascii=False)


def install_camera_iq(project: Path, target: Path):
    source = project / "config/isp"
    linear = source / "imx415-bt709-full.json"
    for name, destination in (
        (linear.name, "opt/rk3576/config"),
        ("91-rk3576-color.conf", "etc/systemd/system/rkaiq_3A.service.d"),
        ("96-k7-camera-iq.conf", "etc/systemd/system/rkaiq_3A.service.d"),
        ("k7-iq-select.service", "etc/systemd/system"),
        ("k7-iq-select", "opt/rk3576/bin"),
        ("k7-camera-boot-diagnostics", "opt/rk3576/bin"),
        ("k7-camera-boot-diagnostics.service", "etc/systemd/system"),
        ("k7-camera-boot-diagnostics.timer", "etc/systemd/system"),
    ):
        directory = target / destination
        directory.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source / name, directory / name)
    hdr = target / "opt/rk3576/config/imx415-hdr2-gamma-090.json"
    hdr.write_text(hdr2_iq(linear))

    timer = target / "etc/systemd/system/timers.target.wants/k7-camera-boot-diagnostics.timer"
    timer.parent.mkdir(parents=True, exist_ok=True)
    if not timer.is_symlink():
        timer.symlink_to("../k7-camera-boot-diagnostics.timer")
