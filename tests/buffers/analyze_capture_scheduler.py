"""Correlate 4K camera DQBUF and lease metadata with capture TID scheduling."""
import argparse
from bisect import bisect_right
import csv
import json
from pathlib import Path
import re

from analyze_4k_pool_audit import analyze, percentiles


EVENT = re.compile(r"\s(\d+)\.(\d{6}): (\w+): (.*)")
FIELD = re.compile(r"\b(\w+)\s*=\s*([^,\s]+)")


def timestamped_events(path):
    for line in path.read_text().splitlines():
        match = EVENT.search(line)
        if match:
            sec, usec, name, fields = match.groups()
            yield int(sec) * 1_000_000 + int(usec), name, dict(FIELD.findall(fields))


def scheduler_windows(events, tid):
    # Sleep begins at a non-runnable switch-out. Only a wakeup can make
    # that thread runnable again. Preemption starts a runnable interval.
    asleep_since = ready_since = running_since = None
    windows = {"blocked": [], "runnable": [], "running": [], "wake": []}
    for when, name, fields in events:
        if name == "sched_wakeup" and fields.get("pid") == tid:
            if asleep_since is not None:
                windows["blocked"].append((asleep_since, when))
            asleep_since = None
            if ready_since is None:
                ready_since = when
                windows["wake"].append(when)
        if name != "sched_switch":
            continue
        if fields.get("prev_pid") == tid:
            if running_since is not None:
                windows["running"].append((running_since, when))
            running_since = None
            if fields["prev_state"].startswith("R"):
                ready_since = when
            else:
                asleep_since = when
        if fields.get("next_pid") == tid:
            if ready_since is not None:
                windows["runnable"].append((ready_since, when))
            asleep_since = ready_since = None
            running_since = when
    return windows


def overlap(windows, start, end):
    return sum(max(0, min(b, end) - max(a, start)) for a, b in windows)


def correlate(run):
    summary = analyze(run)
    with (run / "timeline.csv").open() as stream:
        frames = [{k: int(v) for k, v in row.items() if v} for row in csv.DictReader(stream)]
    lo, hi = frames[0]["dqbuf"] + 9_000_000, frames[-1]["dqbuf"] - 1_000_000
    tid = (run / "capture-tid.txt").read_text().strip()
    events = sorted(timestamped_events(run / "kernel.trace"))
    windows = scheduler_windows(events, tid)
    kernel_dq = {int(f["sequence"]): (t, int(f["index"])) for t, n, f in events
                 if n == "v4l2_dqbuf"}
    displays = sorted((row["display-retire"], row["seq"]) for row in frames
                      if "display-retire" in row)
    records = []
    for previous, row in zip(frames, frames[1:]):
        if not lo <= row["dqbuf"] <= hi or "qbuf" not in row:
            continue
        when, slot = kernel_dq[row["seq"]]
        assert slot == row["slot"] and 0 <= row["dqbuf"] - when <= 100_000, row
        start = previous["dqbuf"]
        new = dict(row, kernel_dqbuf=when, dq_interval_us=when-start,
                   lease_us=row["qbuf"]-row["dqbuf"])
        for state in ("blocked", "runnable", "running"):
            new[state + "_before_dq_us"] = overlap(windows[state], start, when)
        presented = row.get("display-retire")
        if presented is not None:
            next_display = bisect_right(displays, (presented, row["seq"]))
            if next_display < len(displays):
                successor_us, successor_sequence = displays[next_display]
                new["next_display_sequence"] = successor_sequence
                new["qbuf_after_next_display_us"] = row["qbuf"] - successor_us
        records.append(new)
    woke_at = set(windows["wake"])
    evidence = {
        "capture_tid": tid, "matched_frames": len(records),
        "wake_to_run": percentiles([b-a for a, b in windows["runnable"]
                                    if lo <= a <= hi and a in woke_at]),
        "dq_interval": percentiles([r["dq_interval_us"] for r in records]),
        "slowest_dequeue": max(records, key=lambda r: r["dq_interval_us"]),
        "slowest_return": max(records, key=lambda r: r["lease_us"]),
    }
    (run / "schedule-frames.json").write_text(json.dumps(records) + "\n")
    return {"lease": summary, "scheduler": evidence}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    print(json.dumps(correlate(parser.parse_args().run), indent=2))
