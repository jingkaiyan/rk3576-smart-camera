"""Summarize paired K7 sampling windows. Missing observations invalidate a run."""
import json
from pathlib import Path
import re
import sys


def values(pattern, text):
    result = re.findall(pattern, text, flags=re.M)
    if not result:
        raise ValueError(f"Missing {pattern}")
    return result


def summarize(stem):
    log = Path(stem + ".log").read_text(errors="replace")
    perf = Path(stem + ".perf").read_text(errors="replace")
    ui, = [json.loads(line) for line in log.splitlines() if line.startswith('{"audio_playback"')]
    owner, = [json.loads(line) for line in log.splitlines() if line.startswith('{"frames"')]
    ai = ui["detection"]
    if ai["error"] or not ai["frames"] or owner["failed"]:
        raise ValueError(f"Invalid session {stem}")
    load = [int(s) for s in values(r"^(\d+)@\d+Hz", log)]
    cpu = float(values(r"([\d.]+) msec task-clock", perf)[0])
    hold_n, hold_bound, hold = values(r"hold samples=(\d+) p99_us([<>=]+)(\d+)", perf)[0]
    wake_n, wake_bound, wake = values(r"wake samples=(\d+) p99_us([<>=]+)(\d+)", perf)[0]
    measured = dict(re.findall(r"(\w+)=(\d+)", values(r"^map=.*", perf)[0]))
    return dict(run=Path(stem).name, qt_cpu_ms=cpu, qt_cpu_ms_per_dq=round(cpu/int(hold_n), 3),
                pairs=int(hold_n), hold_us=hold_bound+hold, wake_us=wake_bound+wake,
                wake_samples=int(wake_n), dmc_mean=round(sum(load)/len(load), 2),
                cma_min_kib=min(map(int, values(r"CmaFree:\s*(\d+)", log))),
                ai_fps=round(ai["fps"], 2), ai_frames=ai["frames"],
                rga_calls=ai["rga_calls"], captured=owner["device_frames"],
                returned=owner["delivered"] == owner["released"],
                cif=max(map(int, values(r"csi over flow:\s*(\d+)", log))),
                seq_gaps=owner["device_sequence_gaps"],
                isp=max(map(int, values(r"ErrCnt:(\d+)", log))),
                **{k:int(v) for k,v in measured.items()})


if __name__ == "__main__":
    if len(sys.argv) == 1:
        sys.exit("Pass paths to paired .log and .perf files without their suffix")
    print(json.dumps([summarize(stem) for stem in sys.argv[1:]], indent=2))
