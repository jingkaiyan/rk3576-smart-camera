"""Count complete H.265 access units on the isolated synthetic LAN link."""
import time
import gi

gi.require_version('Gst', '1.0')
from gi.repository import Gst

Gst.init(None)
pipe = Gst.parse_launch(
    'udpsrc port=19984 buffer-size=2097152 caps="application/x-rtp,media=video,clock-rate=90000,'
    'encoding-name=H265,payload=96" ! rtpjitterbuffer latency=30 ! rtph265depay ! '
    'video/x-h265,alignment=au ! appsink name=out sync=false')
sink = pipe.get_by_name('out')
count = size = gaps = 0
pipe.set_state(Gst.State.PLAYING)
try:
    while True:
        sample = sink.emit('try-pull-sample', (2 if count else 15)*Gst.SECOND)
        if not sample:
            break
        buf = sample.get_buffer()
        now = time.monotonic()
        print("rx_us", count, time.time_ns() // 1000)
        if not count:
            print(sample.get_caps().get_structure(0).get_int('width')[1],
                  sample.get_caps().get_structure(0).get_int('height')[1])
            start = now
        elif buf.has_flags(Gst.BufferFlags.DISCONT):
            gaps += 1
        last = now
        size += buf.get_size()
        count += 1
finally:
    pipe.set_state(Gst.State.NULL)
if count < 2:
    raise SystemExit("No complete stream")
print(dict(au=count, fps=(count-1)/(last-start), mbps=size*8e-6/(last-start), gaps=gaps))
