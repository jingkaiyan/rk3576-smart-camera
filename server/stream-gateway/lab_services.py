"""Install and manage this project's four services in the lab account's user manager."""
import argparse
import os
from pathlib import Path
import signal
import subprocess
import time

BASE = Path("/home/yf_disk/jky/rk3576-yocto")
GATEWAY = BASE / "gateway"
SERVICES = {
    "turn": (["/usr/bin/turnserver", "-c", str(BASE / "turn/turnserver.conf")],
             BASE / "turn/turnserver.pid", BASE / "turn/turnserver.conf"),
    "media": ([str(GATEWAY / "srs/srs-6.0-r4/trunk/objs/srs"), "-c", str(GATEWAY / "srs/camera.conf")],
              GATEWAY / "srs/srs.pid", GATEWAY / "srs/srs-6.0-r4/trunk/objs/srs"),
    "watch": (["/usr/bin/python3.10", str(GATEWAY / "support/stream-gateway/watch_server.py")],
              GATEWAY / "watch.pid", GATEWAY / "support/stream-gateway/watch_server.py"),
    "ingress": ([str(BASE / ".watch-relay/cloudflared"), "tunnel",
                 "--url", "http://127.0.0.1:8877", "--protocol", "http2",
                 "--edge-ip-version", "4", "--no-autoupdate"],
                GATEWAY / "ingress.pid", BASE / ".watch-relay/cloudflared"),
}

def systemctl(*args, check=True):
    return subprocess.run(["systemctl", "--user", *args], check=check)

def stop_manual(pidfile, expected):
    if not pidfile.exists():
        return
    pid = int(pidfile.read_text().strip())
    proc = Path("/proc") / str(pid)
    try:
        if proc.stat().st_uid != os.getuid():
            return
        arguments = (proc / "cmdline").read_bytes().split(b"\0")
        if os.fsencode(expected) not in arguments:
            return
        os.kill(pid, signal.SIGTERM)
        time.sleep(1)
    except ProcessLookupError:
        pass
    except FileNotFoundError:
        pass

def install():
    units = GATEWAY / "systemd"
    units.mkdir(exist_ok=True)
    for name, (command, pidfile, expected) in SERVICES.items():
        unit_name = f"rk3576-lab-{name}.service"
        active = subprocess.run(["systemctl", "--user", "is-active", "--quiet", unit_name]).returncode == 0
        if not active:
            stop_manual(pidfile, expected)
        after = "After=network-online.target"
        if name == "watch":
            after += "\nWants=rk3576-lab-media.service\nAfter=rk3576-lab-media.service"
        unit = units / unit_name
        unit.write_text(f"""[Unit]
Description=RK3576 lab {name}
{after}

[Service]
WorkingDirectory={GATEWAY}
Environment=PYTHONPATH={GATEWAY}/python-runtime
ExecStart={' '.join(command)}
Restart=on-failure
RestartSec=5
TimeoutStopSec=15
UMask=0077
StandardOutput=append:{GATEWAY}/{name}.service.log
StandardError=append:{GATEWAY}/{name}.service.log

[Install]
WantedBy=default.target
""")
        systemctl("link", "--force", str(unit))
    systemctl("daemon-reload")
    systemctl("enable", "--now", *[f"rk3576-lab-{name}.service" for name in SERVICES])

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["install", "status", "restart", "stop"])
    args = parser.parse_args()
    if not GATEWAY.is_dir():
        parser.error("Run the deployed copy in the laboratory account.")
    os.environ["XDG_RUNTIME_DIR"] = f"/run/user/{os.getuid()}"
    if args.action == "install":
        install()
    else:
        systemctl(args.action, *[f"rk3576-lab-{name}.service" for name in SERVICES],
                  check=args.action != "status")

if __name__ == "__main__":
    main()
