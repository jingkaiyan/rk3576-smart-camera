"""Start only the project's user services, keeping persistent files in the lab work tree."""

import configparser
from pathlib import Path
import shlex
import subprocess

root = Path(__file__).resolve().parent
for role in ("signal",):
    unit = f"rk3576-c2-{role}.service"
    if subprocess.run(["systemctl", "--user", "is-active", "--quiet", unit]).returncode == 0:
        continue
    config = configparser.ConfigParser(interpolation=None)
    config.read(root / unit)
    section = config["Service"]
    args = ["systemd-run", "--user", "--collect", "--unit=" + unit]
    for key in (
        "WorkingDirectory",
        "Restart",
        "RestartSec",
        "UMask",
        "StandardOutput",
        "StandardError",
    ):
        if key in section:
            args.append("--property=" + key + "=" + section[key])
    subprocess.run(args + shlex.split(section["ExecStart"]), check=True, timeout=10)
