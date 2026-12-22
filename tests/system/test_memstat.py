"""Validate accounting with synthetic fdinfo, followed by a live procfs smoke test."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

exe = sys.argv[1]
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    root.joinpath("meminfo").write_text("MemAvailable: 321 kB\nCmaFree: 124 kB\n")
    for pid in ("301", "302"):
        base = root / pid
        (base / "fdinfo").mkdir(parents=True)
        (base / "stat").write_text(pid + " (abc ) xyz) S " + "0 " * 6 + "37 99 5 77 " + "0 " * 8 + "83\n")
        (base / "status").write_text("VmRSS: 3000 kB\n")
        (base / "smaps_rollup").write_text("Pss: 1000 kB\n")
        for fd in ("4", "7"):
            (base / "fdinfo" / fd).write_text("ino: 19\nexp_name: test\nsize: 4096\n")
        (base / "fdinfo/6").write_text("ino: 18\nsize: 1\n")
    args = [exe, "--pid", "301", "--pid", "302", "--proc-root", tmp]
    def read():
        return json.loads(subprocess.check_output(args))
    data = read()
    assert "dmabuf_refs" not in data["processes"][0]
    details=json.loads(subprocess.check_output(args+["--objects"]))
    for proc in details["processes"]:
        assert (proc["minor_faults"],proc["major_faults"])==(37,5)
        assert sorted((r["fd"],r["inode"],r["bytes"]) for r in proc["dmabuf_refs"])==[(4,19,4096),(7,19,4096)]
    assert data["unique_dmabuf_bytes"] == 4096 and data["unique_dmabuf_seen"] == 1
    assert data["cma_free_kib"] == 124 and data["psi_some_total_us"] is None
    for p in data["processes"]:
        assert p["pss_kib"] == 1000 and p["rss_kib"] == 3000 and p["start_ticks"] == 83
        assert p["fd_count"] == 3 and p["dmabuf_fd_seen"] == 2 and p["dmabuf_bytes"] == 4096
    (base / "fdinfo/7").write_text("ino: 20\nexp_name: test\nsize: 8192\n")
    assert read()["unique_dmabuf_bytes"] == 12288
    (base / "fdinfo/7").write_text("ino: 20\nexp_name: test\n")
    assert read()["unique_dmabuf_bytes"] is None
    (base / "fdinfo/7").write_text("")
    uncertain = read()["processes"][1]
    assert uncertain["unreadable"] == 1 and uncertain["dmabuf_bytes"] is None
    with subprocess.Popen(args+["--samples","2","--interval-ms","300"],
                          text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
        assert json.loads(child.stdout.readline())["processes"][1]["start_ticks"] == 83
        (base / "stat").write_text("302 (new) S " + "0 " * 18 + "84\n")
        stdout, stderr = child.communicate(timeout=5)
        assert child.returncode and not stdout and "PID changed" in stderr
    (base / "stat").unlink()
    assert subprocess.run(args, capture_output=True).returncode != 0

lines = subprocess.check_output([exe, "--samples", "3", "--interval-ms", "10"]).splitlines()
assert len(lines) == 3
assert len({json.loads(line)["processes"][0]["fd_count"] for line in lines}) == 1

