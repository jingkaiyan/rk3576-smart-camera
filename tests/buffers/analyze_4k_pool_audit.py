"""Join metadata emitted by the 4K capture pool audit. No image input."""
import argparse
import collections
import csv
import json
import math
from pathlib import Path


def percentiles(values):
    durations = sorted(values)
    if not durations:
        return None
    return {f"p{q}_ms": round(durations[math.ceil(len(durations) * q / 100) - 1] / 1000, 3)
            for q in (50, 95, 99, 100)}


def analyze(run):
    events = collections.defaultdict(dict)
    repeats = collections.Counter()
    for line in (run / "trace.log").read_text().splitlines():
        if not line.startswith("pool_audit "):
            continue
        record = dict(part.split("=", 1) for part in line.split()[1:])
        stage = record.pop("stage")
        input_us = int(record["input_us"])
        if stage in events[input_us]:
            repeats[stage] += 1
        events[input_us][stage] = record

    rows = []
    for input_us, stages in sorted(events.items()):
        dequeued = stages.get("dqbuf")
        if dequeued is None:
            continue
        row = {"input_us": input_us}
        row.update({key: int(dequeued[key]) for key in ("gen", "slot", "seq")})
        for stage, counter in stages.items():
            row[stage] = int(counter["at_us"])
        rows.append(row)

    columns = ("input_us", "gen", "slot", "seq", "dqbuf", "qbuf", "stop-release",
               "qbuf-error", "display-retire", "mpp-input-pad", "mpp-output")
    with (run / "timeline.csv").open("w", newline="") as output:
        writer = csv.DictWriter(output, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)

    # Only compare steady samples. All runs start with preview and enable
    # recording later, so exclude the first 9 seconds and final 1 second.
    begin, end = rows[0]["dqbuf"], rows[-1]["dqbuf"]
    steady = [r for r in rows if begin + 9_000_000 <= r["dqbuf"] <= end - 1_000_000]
    requeued = [r for r in steady if "qbuf" in r]
    encoded = [r for r in requeued if "mpp-input-pad" in r and "mpp-output" in r]
    displayed = [r for r in requeued if "display-retire" in r]
    last_by_slot = {}
    ownership_errors = []
    for row in rows:
        slot = row["gen"], row["slot"]
        old = last_by_slot.get(slot)
        if old is not None and not old.get("qbuf", float("inf")) <= row["dqbuf"]:
            ownership_errors.append((slot, old["seq"], row["seq"]))
        last_by_slot[slot] = row

    return {
        "run": run.name, "dequeues": len(rows), "steady_dequeues": len(steady),
        "steady_requeues": len(requeued), "mpp_pts_pairs": len(encoded),
        "display_pts_pairs": len(displayed), "repeated_stage_pts": dict(repeats),
        "qbuf_errors": sum("qbuf-error" in r for r in rows),
        "ownership_errors": ownership_errors,
        "dq_to_q": percentiles([r["qbuf"] - r["dqbuf"] for r in requeued]),
        "mpp_ingress_to_encoded": percentiles(
            [r["mpp-output"] - r["mpp-input-pad"] for r in encoded]),
        "dq_to_q_displayed": percentiles([r["qbuf"] - r["dqbuf"] for r in displayed]),
        "dq_to_q_encoded_without_display": percentiles(
            [r["qbuf"] - r["dqbuf"] for r in encoded if "display-retire" not in r]),
        "encoded_output_logged_after_qbuf": sum(r["mpp-output"] > r["qbuf"] for r in encoded),
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", nargs="+", type=Path)
    args = parser.parse_args()
    print(json.dumps([analyze(run) for run in args.runs], indent=2))
