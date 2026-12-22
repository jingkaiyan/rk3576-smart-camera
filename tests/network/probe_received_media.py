"""Decode a board-local test recording and emit only counts/caps, never media."""
import argparse
import json
import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst

parser = argparse.ArgumentParser()
parser.add_argument("media")
parser.add_argument("--container", choices=["ts"], required=True)
args = parser.parse_args()
Gst.init(None)
demux = "tsdemux"
pipeline = Gst.parse_launch(
    "filesrc name=input ! " + demux + " name=demux "
    "demux. ! queue ! h265parse ! mppvideodec ! "
    "fakesink name=video sync=false signal-handoffs=true "
    "demux. ! queue ! aacparse ! faad ! "
    "fakesink name=audio sync=false signal-handoffs=true"
)
pipeline.get_by_name("input").set_property("location", args.media)
result = {"decoder": "mppvideodec", "video_frames": 0, "audio_buffers": 0}
def count_video(sink, buffer, pad):
    result["video_frames"] += 1
    caps = pad.get_current_caps().get_structure(0)
    result["width"] = caps.get_value("width")
    result["height"] = caps.get_value("height")
def count_audio(sink, buffer, pad):
    result["audio_buffers"] += 1
pipeline.get_by_name("video").connect("handoff", count_video)
pipeline.get_by_name("audio").connect("handoff", count_audio)
try:
    pipeline.set_state(Gst.State.PLAYING)
    message = pipeline.get_bus().timed_pop_filtered(45 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
    if message is None:
        raise RuntimeError("Received media decode deadline exceeded")
    if message.type == Gst.MessageType.ERROR:
        error, _ = message.parse_error()
        raise RuntimeError("Received media could not be decoded: " + error.domain)
finally:
    pipeline.set_state(Gst.State.NULL)
assert result["video_frames"] > 450 and result["audio_buffers"] > 450
assert result["width"] == 1280 and result["height"] == 720
print(json.dumps(result))
