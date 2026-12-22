"""Stage the qualified linear/HDR2 boot pair on an offline ext4 image."""

from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from bsp_fdt import cells, parse

BOOT_SIZE = 64 * 1024**2
STAGING = "/opt/rk3576/hdr2-boot-staging-v1"
SENSOR = "/i2c@2acb0000/imx415_3@1a"


def camera_boot_pair(project, directory, root_uuid, digest):
    switch = project / "bsp/drivers/k7-camera-boot-mode"
    files = {mode: directory / filename for mode, filename in (
        ("linear", "boot-original.img"), ("hdr2", "boot-hdr2.img")
    )}
    hashes = {}
    regions = {}
    device_trees = {}
    for mode, path in files.items():
        expected, = re.findall(rf"^{mode}=([0-9a-f]{{64}})$", switch.read_text(), re.M)
        if path.stat().st_size != BOOT_SIZE or digest(path) != expected:
            raise ValueError(f"{mode} FIT differs from the working switch service")
        hashes[mode] = expected
        data = path.read_bytes()
        nodes, _ = parse(data)
        regions[mode] = {}
        for name in ("fdt", "kernel", "resource"):
            props = nodes[f"/images/{name}"]
            offset, = cells(props["data-position"])
            length, = cells(props["data-size"])
            regions[mode][name] = data[offset:offset + length]
        tree, _ = parse(regions[mode]["fdt"])
        if f"root=PARTUUID={root_uuid}".encode() not in tree["/chosen"]["bootargs"].rstrip(bytes(1)).split():
            raise ValueError(f"{mode} FIT expects a different root partition")
        device_trees[mode] = tree
        sensor = tree[SENSOR]
        expected_clock, expected_mode = (24_000_000, 0) if mode == "linear" else (37_125_000, 5)
        if (cells(sensor["assigned-clock-rates"]) != [expected_clock]
                or cells(sensor.get("rockchip,camera-hdr-mode", bytes(4))) != [expected_mode]):
            raise ValueError(f"{mode} FIT has unexpected IMX415 configuration")
    for name in ("kernel", "resource"):
        if regions["linear"][name] != regions["hdr2"][name]:
            raise ValueError(f"FIT pair uses different {name} payloads")
    expected = device_trees["linear"]
    hdr2_sensor = device_trees["hdr2"][SENSOR]
    for key in ("assigned-clock-parents", "assigned-clock-rates", "rockchip,camera-hdr-mode"):
        expected[SENSOR][key] = hdr2_sensor[key]
    if expected != device_trees["hdr2"]:
        raise ValueError("HDR2 FIT changes more than the sensor boot properties")
    tool = project / "build/bsp-sdk/vendor/u-boot/tools/resource_tool"
    with tempfile.TemporaryDirectory(prefix="verify-camera-resource-") as tmp:
        tmp = Path(tmp)
        resource = tmp / "resource.img"
        resource.write_bytes(regions["linear"]["resource"])
        dst = tmp / "unpacked"
        subprocess.run([tool, "--unpack", f"--image={resource}", dst], check=True)
        trees = list(dst.glob("*.dtb"))
        for path in trees:
            tree, _ = parse(path.read_bytes())
            if f"root=PARTUUID={root_uuid}".encode() not in tree["/chosen"]["bootargs"].rstrip(bytes(1)).split():
                raise ValueError(f"Unexpected root partition in resource DTB {path.name}")
    if not trees:
        raise ValueError("Qualified FIT contains no resource device trees")
    return files, hashes, len(trees)


def stage_camera_boot(project, base, output, files, digest):
    fs_tools = project / "build/bsp-sdk/rootfs-display-out/host/sbin"
    debugfs = fs_tools / "debugfs"
    e2fsck = fs_tools / "e2fsck"
    rootfs = output / "rootfs-camera-modes.ext4"
    shutil.copyfile(base, rootfs)
    paths = {
        f"{STAGING}/{files['linear'].name}": files["linear"],
        f"{STAGING}/{files['hdr2'].name}": files["hdr2"],
        "/opt/rk3576/bin/k7-camera-boot-mode": project / "bsp/drivers/k7-camera-boot-mode",
        "/etc/systemd/system/k7-camera-mode@.service": project / "bsp/drivers/k7-camera-mode@.service",
    }
    with tempfile.TemporaryDirectory(prefix="verify-camera-root-", dir=output) as work:
        work = Path(work)
        commands = [f"mkdir {STAGING}"]
        commands.extend(f'write "{source}" {dest}' for dest, source in paths.items())
        commands.append("set_inode_field /opt/rk3576/bin/k7-camera-boot-mode mode 0100755")
        batch = work / "stage.txt"
        batch.write_text("\n".join(commands) + "\n")
        subprocess.run([debugfs, "-w", "-f", batch, rootfs], check=True)
        subprocess.run([e2fsck, "-fn", rootfs], check=True)
        for index, (dest, source) in enumerate(paths.items()):
            readback = work / str(index)
            subprocess.run([debugfs, "-R", f'dump {dest} "{readback}"', rootfs],
                           check=True, stdout=subprocess.PIPE)
            if digest(readback) != digest(source):
                raise ValueError(f"SD rootfs readback differs at {dest}")
        metadata = subprocess.check_output(
            [debugfs, "-R", "stat /opt/rk3576/bin/k7-camera-boot-mode", rootfs], text=True
        )
        if not re.search(r"Mode:\s+0755\b", metadata):
            raise ValueError("Camera boot selector is not executable")
    return rootfs
