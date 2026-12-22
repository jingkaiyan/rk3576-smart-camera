#!/usr/bin/env python3
"""Offline DTS generation/compilation checks; does not open a camera device."""

import argparse
from pathlib import Path
import subprocess
import sys


def run(command, *, okay=True, **kwargs):
    result = subprocess.run(command, text=True, capture_output=True, **kwargs)
    if okay and result.returncode:
        raise RuntimeError(f"command failed: {command}\n{result.stderr}")
    if not okay and result.returncode == 0:
        raise RuntimeError(f"unexpected success: {command}")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--generator", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    kernel = args.kernel.resolve()
    args.output.mkdir(parents=True, exist_ok=False)
    dts_dir = kernel / "arch/arm64/boot/dts/rockchip"
    tests = 0

    def get(dtb, node, prop, kind="s"):
        return run(["fdtget", "-t", kind, str(dtb), node, prop]).stdout.strip()

    def compile_profile(tag, port, rate, address, source="external", active=True):
        nonlocal tests
        dts = args.output / f"{tag}.dts"
        command = [sys.executable, str(args.generator), "--port", str(port),
                   "--address", hex(address), "--clock-source", source,
                   "--clock-hz", str(rate), "--module-name", "TEST-ONLY-NOT-HARDWARE",
                   "--lens-name", "TEST-ONLY-NOT-IQ", "--output", str(dts)]
        if active:
            command += ["--status", "okay"]
        if source == "soc":
            clock = {0: 0, 1: 1, 3: 2}[port]
            command += ["--soc-clock-id", f"CLK_MIPI_CAMERAOUT_M{clock}",
                        "--soc-clock-pin", f"cam_clk{clock}m0_clk{clock}"]
        run(command)
        pp = run(["cpp", "-nostdinc", "-undef", "-D__DTS__", "-x", "assembler-with-cpp",
                  "-I", str(dts_dir), "-I", str(kernel / "include"), str(dts)])
        preprocessed = args.output / f"{tag}.preprocessed.dts"
        preprocessed.write_text(pp.stdout, encoding="utf-8")
        dtb = args.output / f"{tag}.dtb"
        compiled = run(["dtc", "-@", "-I", "dts", "-O", "dtb", "-o", str(dtb), str(preprocessed)])
        (args.output / f"{tag}.dtc.log").write_text(compiled.stderr, encoding="utf-8")
        for other in (0, 1, 3):
            node = get(dtb, "/__symbols__", f"imx415_{other}")
            expected = "okay" if active and other == port else "disabled"
            assert get(dtb, node, "status") == expected, (tag, node, expected)
        node = get(dtb, "/__symbols__", f"imx415_{port}")
        assert node.endswith(f"/imx415@{address:x}"), (tag, node)
        assert get(dtb, node, "reg", "x") == f"{address:x}"
        endpoint = get(dtb, "/__symbols__", f"imx415_out{port}")
        receiver = get(dtb, "/__symbols__", f"mipi_in_ucam{port}")
        assert get(dtb, endpoint, "remote-endpoint", "x") == get(dtb, receiver, "phandle", "x")
        assert get(dtb, receiver, "remote-endpoint", "x") == get(dtb, endpoint, "phandle", "x")
        assert get(dtb, endpoint, "data-lanes", "x") == "1 2 3 4"
        if source == "external":
            clock_node = get(dtb, "/__symbols__", "project_imx415_clk")
            assert get(dtb, clock_node, "clock-frequency", "u") == str(rate)
        else:
            assert get(dtb, node, "assigned-clock-rates", "u") == str(rate)
        # A second invocation must not overwrite an existing profile.
        run(command, okay=False)
        tests += 1
        print("PASS", tag)

    for port in (0, 1, 3):
        for rate in (24000000, 37125000):
            compile_profile(f"external-csi{port}-{rate}", port, rate, 0x1a)
        compile_profile(f"soc-reference-csi{port}", port, 24000000, 0x37, source="soc")
    compile_profile("default-disabled", 0, 37125000, 0x18, active=False)
    compile_profile("alternate-address", 1, 37125000, 0x36)

    base = [sys.executable, str(args.generator), "--port", "0", "--address", "0x37",
            "--clock-source", "external", "--clock-hz", "37125000",
            "--module-name", "TEST", "--lens-name", "TEST"]
    for tag, extra in (
        ("unsupported-port", ["--port", "2"]),
        ("unsupported-clock", ["--clock-hz", "27000000"]),
        ("unsupported-address", ["--address", "0x50"]),
        ("missing-soc-pin", ["--clock-source", "soc"]),
        ("conflicting-external-clock", ["--soc-clock-id", "CLK_MIPI_CAMERAOUT_M0"]),
        ("property-injection", ["--module-name", 'bad"; status = "okay']),
    ):
        target = args.output / f"{tag}.dts"
        run(base + extra + ["--output", str(target)], okay=False)
        assert not target.exists(), tag
        tests += 1
        print("PASS", tag)
    print(f"PASS: {tests} cases. Compile-only fixture DTBs, not deployment images.")


if __name__ == "__main__":
    main()
