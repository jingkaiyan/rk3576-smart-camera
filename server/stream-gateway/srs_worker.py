"""GStreamer remux workers. Camera video is never decoded in these workers."""
import json, os
from pathlib import Path
import signal, threading
from srt_io import Reader,Viewers,Incoming
import sys
import gi
gi.require_version("Gst", "1.0")
from gi.repository import Gst
Gst.init(None)
private = Path(__file__).resolve().parents[2] / "config/private/stream-gateway"
config = json.loads((private / "srs.json").read_text())
mode = sys.argv[1]
secret=json.loads((private/"credentials.json").read_text())["publisher"]
main=Reader("127.0.0.1",8890,secret,"camera",immediate_local=mode=="camera")
if mode!="record":
    port={"camera":34610,"camera-1080":34611,"camera-720":34612}[mode]
    viewers=Viewers(port,os.environ.pop("K7_VIEW_SECRET"))
    if mode=="camera":
        while True:
            viewers.send(main.read())
appsrc="appsrc is-live=true format=time block=true max-bytes=524288 do-timestamp=true caps=video/mpegts,systemstream=true,packetsize=188 name="
source=appsrc+"main ! "
if mode == "record":
    graph = (source+"tsdemux name=d "
             "d. ! video/x-h265 ! queue ! h265parse name=first_video config-interval=-1 ! video/x-h265,stream-format=hvc1,alignment=au ! mux.video_0 "
             "d. ! audio/mpeg ! queue ! capssetter caps=audio/mpeg,mpegversion=4 ! aacparse name=first_audio ! audio/mpeg,stream-format=raw ! mux.audio_0 "
             "mp4mux name=mux ! filesink name=output")
else:
    if mode not in ("camera","camera-720","camera-1080"):
        raise ValueError("unknown profile")
    # Auxiliary capture contains video only. Reuse the main AAC track without transcoding.
    if mode=="camera":
        graph=source
    else:
        graph=(appsrc+"input ! tsdemux name=d "
               "d. ! video/x-h265 ! queue ! h265parse name=parser config-interval=-1 ! video/x-h265,stream-format=byte-stream,alignment=au ! identity single-segment=true ! mux. "
               +source+"tsdemux name=dm "
               "dm. ! video/x-h265 ! queue leaky=downstream max-size-buffers=2 ! fakesink sync=false async=false "
               "dm. ! audio/mpeg ! queue ! capssetter caps=audio/mpeg,mpegversion=4 ! aacparse ! identity single-segment=true ! mux. "
               "mpegtsmux name=mux alignment=7 pat-interval=4500 pmt-interval=4500 ! ")
    graph+="appsink name=output sync=false async=false emit-signals=true"
pipe = Gst.parse_launch(graph)
if mode == "record":
    # Write metadata before the payload for HTTP range playback.
    # Gate both tracks on a complete access point.
    # Keep audio in step with the first independently decodable video sample.
    first_pts = None

    def start_at_keyframe(pad, info, video):
        global first_pts
        sample = info.get_buffer()
        if video and first_pts is None and not sample.has_flags(Gst.BufferFlags.DELTA_UNIT):
            first_pts = sample.pts
        if first_pts is None or sample.pts < first_pts:
            return Gst.PadProbeReturn.DROP
        return Gst.PadProbeReturn.REMOVE

    for track in ("first_video", "first_audio"):
        pad = pipe.get_by_name(track).get_static_pad("src")
        pad.add_probe(Gst.PadProbeType.BUFFER, start_at_keyframe, track == "first_video")

    mux = pipe.get_by_name("mux")
    mux.set_property("interleave-time", 100_000_000)
    mux.set_property("faststart", True)
    mux.set_property("faststart-file", sys.argv[2] + ".media")
    pipe.get_by_name("output").set_property("location", sys.argv[2])
else:
    aux=Incoming(38982 if mode.endswith("720") else 38981,
               (private/"substream.key").read_text().strip())
    def send(sink):
        buf=sink.emit("pull-sample").get_buffer()
        data=buf.extract_dup(0,buf.get_size())
        for pos in range(0,len(data),1316):
            viewers.send(data[pos:pos+1316])
        return Gst.FlowReturn.OK
    pipe.get_by_name("output").connect("new-sample",send)
stopping=threading.Event()
def feed(name,source):
    sink=pipe.get_by_name(name)
    try:
        while True:
            if sink.emit("push-buffer",Gst.Buffer.new_wrapped(source.read()))!=Gst.FlowReturn.OK:
                return
    except (EOFError,OSError):
        if not stopping.is_set(): print("SRT input ended",file=sys.stderr)
    finally:
        sink.emit("end-of-stream")
def no_reorder(pad, info):
    buffer = info.get_buffer()
    if buffer is not None and buffer.pts != Gst.CLOCK_TIME_NONE:
        buffer.dts = buffer.pts
    return Gst.PadProbeReturn.OK
if mode not in ("record","camera"):
    pipe.get_by_name("parser").get_static_pad("src").add_probe(Gst.PadProbeType.BUFFER, no_reorder)
signal.signal(signal.SIGINT, lambda *_: pipe.get_by_name("main").emit("end-of-stream"))
threads=[]
try:
    pipe.set_state(Gst.State.PLAYING)
    threads.append(threading.Thread(target=feed,args=("main",main),daemon=True)); threads[-1].start()
    if mode!="record":
        threads.append(threading.Thread(target=feed,args=("input",aux),daemon=True)); threads[-1].start()
    msg = None
    while msg is None:
        msg = pipe.get_bus().timed_pop_filtered(100 * Gst.MSECOND, Gst.MessageType.ERROR | Gst.MessageType.EOS)
    if msg.type == Gst.MessageType.ERROR:
        error, debug = msg.parse_error()
        raise RuntimeError(error.message)
finally:
    stopping.set()
    pipe.set_state(Gst.State.NULL)
    for reader in ([main] if mode=="record" else [main,aux]):
        from srt_io import srt
        srt.srt_close(reader.fd)
    for thread in threads: thread.join(5)
    srt.srt_cleanup()
