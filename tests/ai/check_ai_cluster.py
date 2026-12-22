"""Evaluate K7 inference thread perf/ftrace and encoder.progress snapshots."""
from pathlib import Path
import re
import statistics as stats
import sys


def metrics(path):
    data = Path(path).read_text()
    tids = set(re.search(r'TIDS (\d+) (\d+)', data).groups())
    if len(tids) != 2:
        raise ValueError("Need two inference threads")
    trace = re.findall(r'sched_migrate_task: .*?pid=(\d+) .*?orig_cpu=(\d+) dest_cpu=(\d+)', data)
    if any(t not in tids for t, _, _ in trace):
        raise ValueError("Unexpected thread")
    lost = re.findall(r'overrun:\s*(\d+)', data)
    if len(lost) < 8 or any(map(int, lost)):
        raise ValueError("Incomplete trace")
    cross = sum((int(a) < 4) != (int(b) < 4) for _, a, b in trace)
    perf = {k: float(v) for v, k in re.findall(r'^([\d.]+),[^,]*,([\w-]+),', data, re.M)}
    if perf["cpu-migrations"] > 0 and not trace:
        raise ValueError("Missing migration events")
    a, b = [list(map(int, x)) for x in re.findall(r'^(\d+) (\d+) (\d+) (\d+)$', data, re.M)]
    sec = (b[0] - a[0]) / 1e9
    rows = [dict(re.findall(r'(\w+)=([^ ]+)', line)) for line in data.splitlines()
            if line.startswith('event=ai_budget ')]
    rows = [r for r in rows if a[0] < int(r['at_ns']) <= b[0]]
    if len(rows) < sec * .85 or sec < 1:
        raise ValueError("Missing budget samples")
    def series(key):
        return [float(r[key]) for r in rows]
    def delta(key):
        start, end = map(int, re.findall('"' + key + '":(\\d+)', data))
        return end - start
    errors = list(map(int, re.findall(r'ErrCnt:(\d+)', data)))
    losses = list(map(int, re.findall(r'frameloss:(\d+)', data)))
    if len(errors) != 2 or len(losses) != 4 or data.count("Size:1920x1080") != 2:
        raise ValueError("Missing ISP counters or wrong profile")
    if any(end < start for start, end in zip(a, b)) or delta("frame") <= 0:
        raise ValueError("Counters reset or inference stalled")
    frames = delta("frame")
    return dict(seconds=sec, capture=(b[1]-a[1])/sec, encode=(b[3]-a[3])/sec,
                ai=stats.mean(series("fps")), frames=frames,
                p95median=stats.median(series("age95_ms")), p95max=max(series("age95_ms")),
                p99max=max(series("age99_ms")), ddr=stats.mean(series("ddr")),
                cross=cross, migrations=len(trace), perf_migrations=perf["cpu-migrations"],
                cpu_ms=perf["task-clock"]/frames, switches=perf["context-switches"],
                cycles_M=perf["cycles"]/frames/1e6,
                miss_pct=100*perf["cache-misses"]/perf["cache-references"],
                misses_per_frame=perf["cache-misses"]/frames,
                expired=delta("expired"), gaps=delta("ipcGaps"),
                isp=errors[1]-errors[0], loss=sum(losses[2:])-sum(losses[:2]),
                unhealthy=series("video_ok").count(0), samples=len(rows),
                min_rate=min(series("rate")), late=sum(series("late")))


if __name__ == "__main__":
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixed", action="store_true", help="Require zero cross-cluster migrations at 60 fps target")
    parser.add_argument("files", nargs="+")
    args = parser.parse_args()
    for file in args.files:
        m = metrics(file)
        print(Path(file).stem, " ".join(f"{k}={round(v, 3)}" for k, v in m.items()))
        if min(m["capture"], m["encode"]) < 58.5 or any(
            m[k] for k in ("gaps", "expired", "isp", "loss", "unhealthy")
        ):
            sys.exit(f"{file}: video or inference continuity failure")
        if args.fixed and (m["cross"] or m["min_rate"] < 60 or m["ai"] < 58.5):
            sys.exit(f"{file}: unexpected migration or AI slowdown")

