"""Inspect synthetic board-local MP4: decode counts, PCM level and A/V timestamps."""
import argparse
import array
import json
import math
import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst

parser = argparse.ArgumentParser()
parser.add_argument("media")
args = parser.parse_args()
Gst.init(None)
pipeline = Gst.parse_launch(
    "filesrc name=input ! qtdemux name=d "
    "d. ! queue ! h265parse ! mppvideodec ! fakesink name=video sync=false signal-handoffs=true "
    "d. ! queue ! aacparse ! faad ! audioconvert ! audioresample ! "
    "audio/x-raw,format=S16LE,rate=48000,channels=1 ! "
    "fakesink name=audio sync=false signal-handoffs=true"
)
pipeline.get_by_name("input").set_property("location", args.media)
result = {"video_frames": 0, "audio_buffers": 0}
energy = [0, 0]
def observe(sink, buffer, pad, kind):
    key = "video_frames" if kind == "video" else "audio_buffers"
    result[key] += 1
    event = pad.get_sticky_event(Gst.EventType.SEGMENT, 0)
    segment = event.parse_segment()
    stamp = segment.to_running_time(Gst.Format.TIME, buffer.pts)
    if stamp != Gst.CLOCK_TIME_NONE:
        result.setdefault(kind + "_first_ms", stamp / Gst.MSECOND)
        result[kind + "_last_ms"] = (stamp + (buffer.duration if buffer.duration != Gst.CLOCK_TIME_NONE else 0)) / Gst.MSECOND
    if kind == "video":
        caps = pad.get_current_caps().get_structure(0)
        result["width"] = caps.get_value("width")
        result["height"] = caps.get_value("height")
    else:
        valid, mapped = buffer.map(Gst.MapFlags.READ)
        if valid:
            samples = array.array("h", mapped.data)
            energy[0] += sum(sample * sample for sample in samples)
            energy[1] += len(samples)
            buffer.unmap(mapped)
pipeline.get_by_name("video").connect("handoff", observe, "video")
pipeline.get_by_name("audio").connect("handoff", observe, "audio")
try:
    pipeline.set_state(Gst.State.PLAYING)
    message = pipeline.get_bus().timed_pop_filtered(20 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
    if message is None or message.type != Gst.MessageType.EOS:
        raise RuntimeError("MP4 failed to decode both tracks")
finally:
    pipeline.set_state(Gst.State.NULL)
result["audio_rms"] = math.sqrt(energy[0] / max(energy[1], 1)) / 32768
result["start_skew_ms"] = abs(result["video_first_ms"] - result["audio_first_ms"])
result["end_skew_ms"] = abs(result["video_last_ms"] - result["audio_last_ms"])
assert result["width"] == 640 and result["height"] == 480
assert result["video_frames"] > 30 and result["audio_buffers"] > 50
assert 0.003 < result["audio_rms"] < 0.03, "Recorded stream is silent or not the low-level synthetic tone"
assert result["start_skew_ms"] < 150 and result["end_skew_ms"] < 150
print(json.dumps(result))
