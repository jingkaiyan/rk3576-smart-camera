"""Offline checks on synthetic B2 artifacts only. Never used in the media path."""
import hashlib
import json
import subprocess
import sys
from pathlib import Path

root = Path(sys.argv[1])
metadata, = root.glob("*.mp4.event.json")
event = json.loads(metadata.read_text())
clip = root / event["artifact"]
assert event["actual_pre_ms"] == 5000 and event["post_seconds"] == 15
assert len(event["events"]) == 2 and event["microphone"] is False
assert event["video_codec"] == "h265"
assert hashlib.sha256(clip.read_bytes()).hexdigest() == event["sha256"]
for name, expected in [("normal", 1560), ("slow", 960)]:
    r = json.loads((root / (name + ".json")).read_text())
    assert r["ordered"] and r["live_frames"] == expected, name
    assert r["queue_peak_bytes"] <= r["queue_limit_bytes"]
    if name == "normal":
        assert r["merged"] == r["duplicates"] == r["completed"] == 1
    else:
        assert r["error"] == "event_writer_backpressure" and r["completed"] == 0


def verify(path, count, audio):
    result = subprocess.check_output([
        "ffprobe", "-v", "error", "-show_streams", "-show_packets", "-show_entries",
        "packet=stream_index,pts_time,dts_time,flags", "-of", "json", str(path)])
    data = json.loads(result)
    streams = data["streams"]
    assert len(streams) == 1 + int(audio)
    v, = [s for s in streams if s["codec_type"] == "video"]
    assert (v["codec_name"], v["codec_tag_string"]) == ("hevc", "hvc1")
    assert (v["width"], v["height"]) == (3840, 2160)
    assert v["avg_frame_rate"] == "60/1"
    packets = [p for p in data["packets"] if p["stream_index"] == v["index"]]
    assert len(packets) == count and "K" in packets[0]["flags"]
    for i, packet in enumerate(packets):
        for stamp in ("pts_time", "dts_time"):
            assert abs(float(packet[stamp]) - i / 60) < 0.001, (stamp, i)
    if audio:
        a, = [s for s in streams if s["codec_name"] == "aac"]
        skew = abs(float(a["duration"]) - float(v["duration"]))
        assert skew < 0.025 and abs(float(a["start_time"]) - float(v["start_time"])) < 0.025
        print("Track duration delta (ms)", round(1000 * skew, 3))
    subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-xerror", "-threads", "3",
                    "-i", str(path), "-map", "0", "-f", "null", "-"], check=True)
    print(path.name, "PASS", count, "frames")


verify(clip, 1321, False)
if len(sys.argv) == 3:
    verify(Path(sys.argv[2]), 180, True)
