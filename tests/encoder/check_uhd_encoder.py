"""Check one K7 probe run. Read camera.log from stdin; return nonzero on gaps."""
import json
import re
import sys

COUNTERS = ("raw", "in", "out", "au", "bytes", "keys", "bad", "gaps", "rejected", "errors")


def measure(lines, seconds=600):
    rows = []
    sequence_gaps = 0
    for line in lines:
        if "event=capture_sequence " in line:
            sequence_gaps += 1
        if "a1 ms=" not in line:
            continue
        row = dict(item.split("=") for item in line.split("a1 ")[-1].split())
        sample = {key: int(value) for key, value in row.items()}
        sample["sequence_events"] = sequence_gaps
        rows.append(sample)
    for prev, cur in zip(rows, rows[1:]):
        if not 0 < cur["ms"] - prev["ms"] < 2000:
            raise ValueError("Restart or missing sample")
        if any(cur[k] < prev[k] for k in COUNTERS):
            raise ValueError("Counter reset")

    steady = [r for r in rows if r["ms"] >= 10000]
    if len(steady) < 2:
        raise ValueError("No steady window")
    first = steady[0]
    last = next((r for r in steady if r["ms"] - first["ms"] >= seconds * 1000), None)
    if last is None:
        raise ValueError("Insufficient duration after warmup")
    window = [r for r in steady if r["ms"] <= last["ms"]]
    if any((r["width"], r["height"]) != (3840, 2160) for r in window):
        raise ValueError("Unexpected source geometry")
    diff = {k: last[k] - first[k] for k in first if k not in ("width", "height")}
    elapsed = diff["ms"] / 1000
    peak = max(abs(r["in"] - r["au"]) for r in window)
    throughput = min(diff[k] for k in ("raw", "in", "out", "au")) / elapsed
    return dict(seconds=elapsed, fps=diff["au"]/elapsed, mbps=diff["bytes"]*8/elapsed/1e6,
                peak_inflight=peak, throughput_ok=throughput >= 59.9,
                continuity_ok=not any(diff[k] for k in
                    ("bad", "gaps", "rejected", "errors", "sequence_events")),
                clock_ok=abs(diff["pts"] / 1e9 - elapsed) <= 0.1,
                counters=diff)


def qualify(lines, seconds=600):
    result = measure(lines, seconds)
    irq = {}
    for line in lines:
        if "rkvenc-core" in line:
            fields = line.split()
            total = sum(int(x) for x in fields[1:9])
            irq.setdefault(fields[-1], []).append(total)
    result["irq_delta"] = {k: v[-1] - v[0] for k, v in irq.items()}
    text = "".join(lines)
    # The driver resets these counters at stream start. Check every sample,
    # including warmup, so a later reset cannot conceal a fault.
    for name, pattern in (("cif", r"csi over flow:\s*(\d+)"),
                          ("isp", r"ErrCnt:(\d+)"),
                          ("main_loss", r"rkisp_mainpath.*?frameloss:(\d+)")):
        values = [int(v) for v in re.findall(pattern, text)]
        result[name] = max(values) if len(values) >= max(1, seconds // 6) else None
    owners = [json.loads(line) for line in lines if line.startswith('{"frames":')
              and '"device_sequence_gaps"' in line]
    if len(owners) != 1:
        raise ValueError("Need one completed DMA owner summary")
    owner = owners[0]
    result["capture"] = owner
    result["capture_ok"] = (not owner["failed"] and owner["released"] == owner["delivered"]
                            and owner["frames"] == owner["device_frames"]
                            and not any(owner[k] for k in ("credit_skips", "device_sequence_gaps",
                                "delivery_sequence_gaps", "sequence_duplicates", "sequence_backwards")))
    result["sps_ok"] = "sps profile=66 level=52" in text
    counts = result["counters"]
    result["gop_ok"] = abs(counts["keys"] * 30 - counts["au"]) < 30
    result["balanced"] = max(counts[k] for k in ("raw", "in", "out", "au")) - min(
        counts[k] for k in ("raw", "in", "out", "au")) <= 6
    result["passed"] = (all(result[k] for k in ("throughput_ok", "continuity_ok", "clock_ok",
                                               "capture_ok", "sps_ok", "gop_ok", "balanced"))
                        and result["peak_inflight"] <= 6
                        and counts.get("drops") == 0
                        and all(result[k] == 0 for k in ("cif", "isp", "main_loss"))
                        and len(irq) == 2 and min(result["irq_delta"].values()) > 0)
    return result


if __name__ == "__main__":
    try:
        result = qualify([line.decode("utf-8", errors="replace") for line in sys.stdin.buffer])
    except (KeyError, ValueError) as error:
        sys.exit(str(error))
    print(json.dumps(result, indent=2))
    sys.exit(0 if result["passed"] else 1)
