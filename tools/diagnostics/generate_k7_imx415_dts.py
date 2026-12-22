#!/usr/bin/env python3
"""Generate a single-camera DTS against SDK f0640023; never flashes hardware."""

import argparse
from pathlib import Path
import re

PORTS = {
    0: {"i2c": "i2c4", "supply": "vcc_mipidcphy0", "index": 0,
        "nodes": ("csi2_dcphy0", "mipi0_csi2", "rkcif_mipi_lvds",
                  "rkcif_mipi_lvds_sditf", "rkisp_vir0", "rkisp_vir0_sditf", "rkvpss_vir0")},
    1: {"i2c": "i2c5", "supply": "vcc_mipidphy1", "index": 1,
        "nodes": ("csi2_dphy0", "mipi1_csi2", "rkcif_mipi_lvds1",
                  "rkcif_mipi_lvds1_sditf", "rkisp_vir1", "rkisp_vir1_sditf", "rkvpss_vir1")},
    3: {"i2c": "i2c8", "supply": "vcc_mipidphy3", "index": 2,
        "nodes": ("csi2_dphy3", "mipi3_csi2", "rkcif_mipi_lvds3",
                  "rkcif_mipi_lvds3_sditf", "rkisp_vir2", "rkisp_vir2_sditf", "rkvpss_vir2")},
}


def identifier(value):
    if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", value):
        raise argparse.ArgumentTypeError("expected a DTS identifier")
    return value


def text_property(value):
    if not re.fullmatch(r"[A-Za-z0-9_.+ -]{1,100}", value):
        raise argparse.ArgumentTypeError("use 1-100 ASCII letters, digits, spaces, . _ + -")
    return value


def address(value):
    number = int(value, 0)
    # Sensor datasheet, printed p26: SLAMODE straps select these 7-bit addresses.
    if number not in (0x1a, 0x18, 0x36, 0x37):
        raise argparse.ArgumentTypeError("expected one of 0x18, 0x1a, 0x36, 0x37")
    return number


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, choices=PORTS, required=True)
    parser.add_argument("--address", type=address, required=True)
    parser.add_argument("--clock-source", choices=("external", "soc"), required=True)
    # This SDK has 4-lane register tables for 24MHz and 37.125MHz. Other
    # sensor-supported clocks need another verified register table first.
    parser.add_argument("--clock-hz", type=int, choices=(24000000, 37125000), required=True)
    parser.add_argument("--soc-clock-id", type=identifier)
    parser.add_argument("--soc-clock-pin", type=identifier)
    parser.add_argument("--module-name", type=text_property, required=True)
    parser.add_argument("--lens-name", type=text_property, required=True)
    parser.add_argument("--status", choices=("disabled", "okay"), default="disabled")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.clock_source == "soc" and not (args.soc_clock_id and args.soc_clock_pin):
        parser.error("SoC clock requires the schematic-confirmed --soc-clock-id and --soc-clock-pin")
    if args.clock_source == "external" and (args.soc_clock_id or args.soc_clock_pin):
        parser.error("do not drive a SoC clock pin when selecting an external oscillator")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    cfg = PORTS[args.port]
    port = args.port
    lines = [
        "// SPDX-License-Identifier: (GPL-2.0+ OR MIT)",
        "// Generated for SDK f064002390a73b03c58c8afb3c1711dae2e72d64.",
        "// Compile-only until module wiring/clock/address and damaged hardware are checked.",
        "// Sensor disabled does NOT remove connector power: inherited regulators can be always-on.",
        '#include "rk3576-kickpi-k7-linux.dts"',
        "",
    ]
    for other, settings in PORTS.items():
        if other != port:
            lines += [f'&imx415_{other} {{ status = "disabled"; }};']
        state = args.status if other == port else "disabled"
        lines += [f'&{node} {{ status = "{state}"; }};' for node in settings["nodes"]]
    lines += ["", f"/delete-node/ &imx415_{port};", ""]
    if args.clock_source == "external":
        lines += [
            "/ {",
            f"\tproject_imx415_clk: project-imx415-clock-csi{port} {{",
            '\t\tcompatible = "fixed-clock";',
            f"\t\tclock-frequency = <{args.clock_hz}>;",
            "\t\t#clock-cells = <0>;",
            "\t};", "};", "",
        ]
        clock_lines = ["\t\tclocks = <&project_imx415_clk>;"]
    else:
        clock_lines = [
            f"\t\tclocks = <&cru {args.soc_clock_id}>;",
            f"\t\tassigned-clocks = <&cru {args.soc_clock_id}>;",
            f"\t\tassigned-clock-rates = <{args.clock_hz}>;",
            '\t\tpinctrl-names = "default";',
            f"\t\tpinctrl-0 = <&{args.soc_clock_pin}>;",
        ]
    lines += [
        f'&{cfg["i2c"]} {{',
        f"\timx415_{port}: imx415@{args.address:x} {{",
        '\t\tcompatible = "sony,imx415";',
        f'\t\tstatus = "{args.status}";',
        f"\t\treg = <0x{args.address:x}>;",
        *clock_lines,
        '\t\tclock-names = "xvclk";',
        "\t\tpower-domains = <&power RK3576_PD_VI>;",
        f'\t\tavdd-supply = <&{cfg["supply"]}>;',
        f'\t\trockchip,camera-module-index = <{cfg["index"]}>;',
        '\t\trockchip,camera-module-facing = "back";',
        f'\t\trockchip,camera-module-name = "{args.module_name}";',
        f'\t\trockchip,camera-module-lens-name = "{args.lens_name}";',
        "\t\trockchip,camera-hdr-mode = <0>;",
        "\t\t// RESET/PWDN polarity, GPIO wiring and module rail sequencing remain unverified.",
        "\t\t// Do not invent reset-gpios/power-gpios from connector signal names.",
        "\t\tport {",
        f"\t\t\timx415_out{port}: endpoint {{",
        f"\t\t\t\tremote-endpoint = <&mipi_in_ucam{port}>;",
        "\t\t\t\tdata-lanes = <1 2 3 4>;",
        "\t\t\t};", "\t\t};", "\t};", "};", "",
    ]
    # Exclusive create avoids accidentally replacing another board profile.
    with args.output.open("x", encoding="utf-8", newline="\n") as out:
        out.write("\n".join(lines))
    print(args.output)


if __name__ == "__main__":
    main()
