"""Check capture continuity only. A pass does not qualify detection accuracy or power."""
import argparse
import re
from pathlib import Path
from summarize_camera_latency import summarize, values


def check(stem, main, sub):
    data = summarize(stem)
    text = Path(stem + ".log").read_text(errors="replace")
    failures = [name for name in ("cif", "seq_gaps", "isp", "fault") if data[name]]
    if not data["returned"]:
        failures.append("unacknowledged leases")
    if data["captured"] < 3500 or data["ai_frames"] < 1000:
        failures.append("short sample")
    if sub:
        count = int(values(r"^a2 substream frames=(\d+)", text)[-1])
        if count < 1400:
            failures.append("substream output")
    if main:
        last = values(r"^a1 ms=.*", text)[-1]
        stats = dict(re.findall(r"(\w+)=(\d+)", last))
        if int(stats["ms"]) < 60000 or int(stats["au"]) < 3500:
            failures.append("main output")
        failures.extend(name for name in ("bad", "gaps", "drops", "rejected", "errors")
                        if int(stats[name]))
    print(data["run"], ", ".join(failures) or "PASS capture")
    return not failures


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stem", help="Paired 61-second probe log and perf path without suffix")
    parser.add_argument("--main", action="store_true", help="Require the 4K60 encoder")
    parser.add_argument("--sub", action="store_true", help="Require the 1080p tee encoder")
    args = parser.parse_args()
    raise SystemExit(0 if check(args.stem, args.main, args.sub) else 1)
