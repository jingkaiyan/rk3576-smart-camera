#!/usr/bin/python3
"""Own a KMS session, run the UI as its owner, restore X11 on exit."""
import fcntl
import os
from pathlib import Path
import platform
import json
import shlex
import pwd
import signal
import subprocess
import sys
import time

PROJECT = Path(__file__).resolve().parents[1]
PROGRAM = PROJECT / "build/qt-ui-k7/video_ui-drm"
LEGACY_PROGRAM = PROJECT / "build/qt-ui-k7/video_ui"
OWNER = pwd.getpwuid(PROJECT.stat().st_uid)

def command(args, **kwargs):
    return subprocess.run(args, timeout=20, check=False, **kwargs)

def stop_child(child):
    if child is None or child.poll() is not None:
        return
    os.killpg(child.pid, signal.SIGTERM)
    try:
        child.wait(timeout=8)
    except subprocess.TimeoutExpired:
        os.killpg(child.pid, signal.SIGKILL)
        child.wait(timeout=5)

def desktop_environment():
    env = os.environ.copy()
    env.pop("RKROBOT_PREVIEW_BACKEND", None)
    env.pop("QT_QPA_PLATFORM", None)
    env.pop("QT_QPA_EGLFS_INTEGRATION", None)
    env.update(DISPLAY=":0", XAUTHORITY=str(Path(OWNER.pw_dir) / ".Xauthority"),
               XDG_RUNTIME_DIR=f"/run/user/{OWNER.pw_uid}")
    return env

def stop_previous_ui():
    previous = None
    for entry in Path("/proc").iterdir():
        if not entry.name.isdigit():
            continue
        try:
            args = (entry / "cmdline").read_bytes().split(b"\0")
            if args and args[0] in (os.fsencode(PROGRAM), os.fsencode(LEGACY_PROGRAM)):
                previous = [os.fsdecode(x) for x in args[1:] if x]
                os.kill(int(entry.name), signal.SIGTERM)
                deadline = time.monotonic() + 8
                while entry.exists() and time.monotonic() < deadline:
                    time.sleep(0.1)
                if entry.exists():
                    raise RuntimeError("Current camera UI did not stop; desktop left running")
        except (FileNotFoundError, ProcessLookupError):
            continue
    return previous

class DesktopVncHandoff:
    """Release only this owner's desktop VNC; restore it after X11 returns."""
    def __init__(self):
        self.saved_args = None

    def processes(self):
        for entry in Path("/proc").iterdir():
            if not entry.name.isdigit():
                continue
            try:
                if entry.stat().st_uid != OWNER.pw_uid:
                    continue
                args = [os.fsdecode(value) for value in
                        (entry / "cmdline").read_bytes().split(b"\0") if value]
                if not args or Path(args[0]).name != "x11vnc":
                    continue
                def option(name):
                    index = args.index(name) if name in args else -1
                    return args[index + 1] if 0 <= index < len(args) - 1 else None
                if option("-display") == ":0" and option("-rfbport") == "5900":
                    yield entry, args
            except (FileNotFoundError, ProcessLookupError):
                continue

    def stop(self):
        for entry, args in list(self.processes()):
            self.saved_args = args
            try:
                os.kill(int(entry.name), signal.SIGTERM)
                deadline = time.monotonic() + 4
                while entry.exists() and time.monotonic() < deadline:
                    time.sleep(0.1)
                if entry.exists():
                    # Verify identity again before terminating an unresponsive loop.
                    if (entry / "cmdline").read_bytes().split(b"\0")[0] == os.fsencode(args[0]):
                        os.kill(int(entry.name), signal.SIGKILL)
            except (FileNotFoundError, ProcessLookupError):
                continue
        print("Desktop VNC released for Qt session", flush=True)

    def restore(self):
        if self.saved_args is None or any(self.processes()):
            return
        subprocess.Popen(["runuser", "-u", OWNER.pw_name, "--"] + self.saved_args,
                         env=desktop_environment(), start_new_session=True,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def session_environment():
    runtime = PROJECT / "build/qt-runtime/usr"
    env = os.environ.copy()
    # Bound glibc arena retention across repeated encoder worker lifecycles.
    env.setdefault("MALLOC_ARENA_MAX", "2")
    env.pop("DISPLAY", None)
    env.pop("XAUTHORITY", None)
    env.update(
        LD_LIBRARY_PATH=str(runtime / "lib/aarch64-linux-gnu"),
        GST_PLUGIN_PATH_1_0=str(PROJECT / "build/qt-ui-k7/qt-plugin") + ":" +
                           str(runtime / "lib/aarch64-linux-gnu/gstreamer-1.0"),
        QML2_IMPORT_PATH=str(runtime / "lib/aarch64-linux-gnu/qt5/qml"),
        GST_REGISTRY_1_0=str(PROJECT / "build/qt-ui-k7/gst-registry-drm.bin"),
        QT_QPA_PLATFORM="eglfs", QT_QPA_EGLFS_INTEGRATION="eglfs_kms",
        QT_QPA_EGLFS_KMS_CONFIG=str(PROJECT / "config/qt-kms.json"),
        QT_QPA_EGLFS_KMS_ATOMIC="1", QT_QPA_EGLFS_KMS_ZPOS="1", RKROBOT_UNIFIED_ATOMIC="1", QT_QPA_EGLFS_HIDECURSOR="0", QT_QPA_EGLFS_NO_LIBINPUT="1",
        RKROBOT_PREVIEW_BACKEND="drm", XDG_RUNTIME_DIR=f"/run/user/{OWNER.pw_uid}",
        GST_GL_PLATFORM="egl", GST_GL_API="gles2")
    return env

class RemoteDesktop:
    """Share the composed KMS output; leave local preview on DMA/DRM."""
    def __init__(self):
        self.directory = Path(f"/run/user/{OWNER.pw_uid}/rk3576-drm-remote")
        self.child = None
        self.acls = []
        self.started = time.monotonic()
        self.args = None
        self.env = None
        self.restarts = 0
        self.warning = ""
        self.next_restart = 0.0

    def start(self):
        self.directory.mkdir(mode=0o700, exist_ok=True)
        os.chown(self.directory, OWNER.pw_uid, OWNER.pw_gid)
        self.directory.chmod(0o700)
        frame = self.directory / "frame.rgb"
        frame.write_bytes(bytes(1280 * 720 * 4))
        os.chown(frame, OWNER.pw_uid, OWNER.pw_gid)
        frame.chmod(0o600)
        (self.directory / "ready.json").unlink(missing_ok=True)
        # Only selected physical input nodes receive temporary session access.
        for node in Path("/dev/input").glob("event*"):
            props = subprocess.check_output(["udevadm", "info", "-q", "property", "-n", str(node)], text=True)
            kinds = ("MOUSE", "KEYBOARD", "TOUCHSCREEN", "TOUCHPAD")
            if not any(f"ID_INPUT_{kind}=1" in props.splitlines() for kind in kinds):
                continue
            stat = node.stat()
            acl = subprocess.check_output(["getfacl", "-p", str(node)])
            subprocess.run(["setfacl", "-m", f"u:{OWNER.pw_name}:rw", str(node)], check=True)
            self.acls.append((node, stat.st_ino, stat.st_rdev, acl))
        env = session_environment()
        env["RKROBOT_DRM_REMOTE_DIR"] = str(self.directory)
        bridge = shlex.join(["/usr/bin/python3", str(PROJECT / "tools/vnc_input_bridge.py")])
        args = ["runuser", "-u", OWNER.pw_name, "--", "x11vnc", "-rawfb",
                f"file:{frame}@1280x720x32:ff0000/ff00/ff", "-rfbport", "5900", "-no6",
                "-rfbauth", str(Path(OWNER.pw_dir) / ".vnc/passwd"), "-forever", "-shared",
                "-pipeinput", bridge, "-cursor", "arrow", "-wait", "100", "-quiet"]
        self.args, self.env = args, env
        self.child = subprocess.Popen(args, env=env, start_new_session=True)
        return env

    def check(self):
        # Losing a remote viewer must never tear down the local KMS session.
        ready = self.directory / "ready.json"
        if time.monotonic() - self.started < 20:
            return
        problem = ""
        if not ready.exists() or time.time() - ready.stat().st_mtime > 8:
            problem = "Remote capture stalled; local Qt remains running"
        else:
            try:
                metadata = json.loads(ready.read_text())
                geometry = (metadata.get("width"), metadata.get("height"), metadata.get("format"))
                if geometry != (1280, 720, "ARGB8888"):
                    problem = "Unsupported remote geometry; local Qt remains running"
            except (OSError, ValueError):
                problem = "Remote metadata unavailable; local Qt remains running"
        if problem:
            if self.warning != problem:
                print(problem, flush=True)
            self.warning = problem
            stop_child(self.child)
            self.child = None
            return
        self.warning = ""
        if self.child is not None and self.child.poll() is None:
            return
        if self.restarts >= 3 or time.monotonic() < self.next_restart:
            return
        self.restarts += 1
        self.next_restart = time.monotonic() + self.restarts * 2
        print(f"Restarting VNC only (attempt {self.restarts}); local Qt unchanged", flush=True)
        self.child = subprocess.Popen(self.args, env=self.env, start_new_session=True)

    def close(self):
        stop_child(self.child)
        for node, inode, device, acl in self.acls:
            if node.exists() and (node.stat().st_ino, node.stat().st_rdev) == (inode, device):
                subprocess.run(["setfacl", "--restore=-"], input=acl, check=False)

def main():
    if os.geteuid() != 0 or platform.machine() != "aarch64":
        raise RuntimeError("Run this launcher with sudo on K7")
    with open("/run/lock/rk3576-display.lock", "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        desktop_was_active = command(["systemctl", "is-active", "--quiet", "display-manager.service"]).returncode == 0
        if not PROGRAM.is_file() or not os.access(PROGRAM, os.X_OK):
            raise RuntimeError("Verified DRM executable is missing")
        password = Path(OWNER.pw_dir) / ".vnc/passwd"
        if not password.is_file() or password.stat().st_size not in (8, 16):
            raise RuntimeError("Existing VNC password file is required")
        stop_previous_ui()
        child = None
        remote = RemoteDesktop()
        desktop_vnc = DesktopVncHandoff()
        def interrupted(*_):
            raise SystemExit(143)
        signal.signal(signal.SIGTERM, interrupted)
        signal.signal(signal.SIGINT, interrupted)
        signal.signal(signal.SIGHUP, interrupted)
        try:
            if command(["runuser", "-u", OWNER.pw_name, "--", "python3",
                        str(PROJECT / "tools/app_release.py"), "guard", "--project", str(PROJECT)]).returncode:
                raise RuntimeError("Application update is active or incomplete; desktop left running")
            if command(["systemctl", "stop", "display-manager.service"]).returncode:
                raise RuntimeError("Cannot release desktop DRM ownership")
            desktop_vnc.stop()
            options = sys.argv[1:]
            defaults = ["--source", "camera", "--auto-start", "--web", "--config", str(PROJECT / "config/user-preferences.json")]
            if not any(value == "--camera-profile" or value.startswith("--camera-profile=") for value in options):
                defaults += ["--camera-profile", "1080p60"]
            args = ["runuser", "-u", OWNER.pw_name, "--", "python3",
                    str(PROJECT / "tools/app_release.py"), "launch", "--project", str(PROJECT),
                    "--", str(PROGRAM)] + defaults + options
            env = remote.start()
            child = subprocess.Popen(args, env=env, start_new_session=True)
            state = {"boot_id": Path("/proc/sys/kernel/random/boot_id").read_text().strip(),
                     "supervisor_pid": os.getpid(), "qt_wrapper_pid": child.pid,
                     "started_monotonic": time.monotonic(), "local_qt_restart": False}
            (remote.directory / "session.json").write_text(json.dumps(state))
            print("KMS session started: " + json.dumps(state), flush=True)
            while child.poll() is None:
                remote.check()
                time.sleep(0.25)
            return child.returncode
        finally:
            stop_child(child)
            remote.close()
            if desktop_was_active:
                command(["systemctl", "start", "display-manager.service"])
                time.sleep(10)
                env = desktop_environment()
                command(["runuser", "-u", OWNER.pw_name, "--", "xrandr", "--output", "HDMI-1",
                         "--mode", "1280x720", "--rate", "60", "--set", "color_format", "rgb",
                         "--set", "color_depth", "24bit"], env=env)
                desktop_vnc.restore()
                # Restore the desktop only. Camera preview remains DRM-only;
                # never relaunch the old RGA camera path automatically.

if __name__ == "__main__":
    try:
        sys.exit(main())
    except (RuntimeError, OSError) as error:
        print(f"DRM session: {error}", file=sys.stderr)
        sys.exit(1)
