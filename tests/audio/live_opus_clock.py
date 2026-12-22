"""Replay deterministic local UDP arrival jitter. No MIC or network required."""
import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst

Gst.init(None)


def measure(frame_ms, repair):
    clock = "audiorate skip-to-first=true tolerance=40000000 ! " if repair else ""
    pipe = Gst.parse_launch(
        "appsrc name=pcm format=time caps=audio/x-raw,format=S16BE,layout=interleaved,"
        "channels=1,rate=48000 ! " + clock + "audioconvert ! "
        f"opusenc frame-size={frame_ms} ! rtpopuspay ! appsink name=rtp sync=false"
    )
    pcm = pipe.get_by_name("pcm")
    out = pipe.get_by_name("rtp")
    stamps = []
    try:
        pipe.set_state(Gst.State.PLAYING)
        for i in range(400):
            buf = Gst.Buffer.new_allocate(None, 960, None)
            buf.memset(0, 0, 960)
            buf.pts = (10 * i + (0, 4, 1, 6, 2)[i % 5]) * Gst.MSECOND
            buf.duration = 10 * Gst.MSECOND
            assert pcm.emit("push-buffer", buf) == Gst.FlowReturn.OK
        pcm.emit("end-of-stream")
        while True:
            sample = out.emit("try-pull-sample", Gst.SECOND)
            if not sample:
                assert out.get_property("eos")
                break
            data = sample.get_buffer().extract_dup(4, 4)
            stamps.append(int.from_bytes(data, "big"))
    finally:
        pipe.set_state(Gst.State.NULL)
    assert len(stamps) >= 4000 // frame_ms
    # First packet accounts for the Opus encoder lookahead. EOS drains the tail.
    return sum((b - a) % (1 << 32) != frame_ms * 48
               for a, b in zip(stamps[1:-2], stamps[2:-1]))


for interval in (10, 20):
    before, after = measure(interval, False), measure(interval, True)
    print(interval, "ms, unexpected RTP intervals before/after:", before, after)
    assert after == 0
