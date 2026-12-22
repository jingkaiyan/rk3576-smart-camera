"""Summarize metadata from repeated K7 recordings on an ext4 filesystem."""
import argparse
from bisect import bisect_left, bisect_right
from collections import Counter
import json
from pathlib import Path
import re

from analyze_capture_scheduler import EVENT
from analyze_4k_pool_audit import percentiles


def counters(path):
    result = {}
    if path.is_file():
        for line in path.read_text().splitlines():
            key, value, *_ = line.split()
            result[key.rstrip(":")] = int(value)
    return result


def dma_objects(path):
    objects = []
    for line in path.read_text().splitlines():
        fields = line.split(maxsplit=6)
        if len(fields) >= 6 and fields[0].isdigit():
            size, _, _, refs, exporter, inode = fields[:6]
            objects.append((int(size), int(refs), exporter, int(inode)))
    return objects


def snapshots(run):
    start = float((run / "launch-time").read_text().split()[0])
    result = []
    for path in sorted(p for p in run.iterdir() if p.is_dir()):
        objects = dma_objects(path / "dma")
        result.append({"sample": path.name,
                       "seconds_from_launch": round(float((path / "time").read_text().split()[0]) - start, 2),
                       **counters(path / "memory"), **counters(path / "rss"),
                       "dma_objects": len(objects),
                       "dma_bytes": sum(row[0] for row in objects),
                       "dma_refs": sum(row[1] for row in objects),
                       "dma_exporters": dict(Counter(row[2] for row in objects))})
    return result


def trace_summary(run):
    counts = Counter()
    entered = {}
    sync = []
    event_times = []
    for line in (run / "kernel.trace").read_text().splitlines():
        m = EVENT.search(line)
        if not m:
            continue
        sec, usec, name, fields = m.groups()
        now = int(sec) * 1_000_000 + int(usec)
        counts[name] += 1
        event_times.append((now, name))
        if name not in ("ext4_sync_file_enter", "ext4_sync_file_exit"):
            continue
        task = re.search(r"-(\d+)\s+\[", line)[1]
        inode = re.search(r"\bino (\d+)", fields)[1]
        key = task, inode
        if name.endswith("_enter"):
            entered[key] = now
        elif key in entered:
            began = entered.pop(key)
            sync.append({"pid": int(task), "inode": int(inode), "start_us": began,
                         "end_us": now, "duration_us": now - began,
                         "ret": int(re.search(r"\bret (-?\d+)", fields)[1])})
    overruns = [int(value) for value in re.findall(r"^(?:overrun|dropped events|commit overrun):\s*(\d+)",
                (run / "kernel-stats.txt").read_text(), re.M)]
    files = {int(line.split()[0]): line.split()[-1].rsplit("/", 1)[-1]
             for line in (run / "files.txt").read_text().splitlines()}
    completed = [dict(item, artifact=files[item["inode"]]) for item in sync
                 if item["inode"] in files]
    frames = (run / "trace.log").read_text()
    stages = {name: [int(t) for t in re.findall(fr"stage={name} [^\n]*?at_us=(\d+)", frames)]
              for name in ("dqbuf", "display-retire", "mpp-output")}
    for item in completed:
        for stage, timestamps in stages.items():
            lo = bisect_left(timestamps, item["start_us"])
            hi = bisect_right(timestamps, item["end_us"])
            nearby = timestamps[max(lo-1, 0):hi+1]
            item[stage + "_during"] = hi - lo
            item[stage + "_max_interval_us"] = max(
                (b-a for a, b in zip(nearby, nearby[1:])), default=0)
    return {"counts": dict(counts), "trace_lost": sum(overruns),
            "sync_latency": percentiles([r["duration_us"] for r in sync]),
            "sync": sync, "recording_sync": completed, "event_times": event_times}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("metadata", type=Path)
    options = parser.parse_args()
    print(json.dumps({"samples": snapshots(options.metadata),
                      "trace": trace_summary(options.metadata)}, indent=2))
