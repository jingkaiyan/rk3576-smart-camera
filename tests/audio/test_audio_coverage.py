"""Late first PCM buffer: fill missing coverage without moving real samples."""
import array
import json
import gi
gi.require_version('Gst', '1.0')
from gi.repository import Gst
Gst.init(None)


def measure(fill):
    graph = ('appsrc name=input format=time caps=audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=1 ! '
             + ('audiorate name=coverage skip-to-first=false tolerance=1000000 ! ' if fill else '')
             + 'fakesink name=out sync=false async=false signal-handoffs=true')
    pipeline = Gst.parse_launch(graph)
    observations = []
    def receive(sink, buffer, pad):
        ok, mapped = buffer.map(Gst.MapFlags.READ)
        assert ok
        samples = array.array('h', mapped.data)
        observations.append((buffer.pts, samples))
        buffer.unmap(mapped)
    pipeline.get_by_name('out').connect('handoff', receive)
    try:
        pipeline.set_state(Gst.State.PLAYING)
        source = pipeline.get_by_name('input')
        for index in range(10):
            # 20 ms buffers, actual tone begins at 500 ms on the original timeline.
            samples = array.array('h', [12000 if index >= 5 else 0] * 960)
            buffer = Gst.Buffer.new_wrapped(samples.tobytes())
            buffer.pts = (400 + index * 20) * Gst.MSECOND
            buffer.duration = 20 * Gst.MSECOND
            assert source.emit('push-buffer', buffer) == Gst.FlowReturn.OK
        source.emit('end-of-stream')
        message = pipeline.get_bus().timed_pop_filtered(5 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
        assert message and message.type == Gst.MessageType.EOS
        first_sound = next(pts + i * Gst.SECOND // 48000
                           for pts, samples in observations for i, sample in enumerate(samples) if sample)
        result = {'fill': fill, 'first_pts_ms': observations[0][0] / Gst.MSECOND,
                  'first_sound_ms': first_sound / Gst.MSECOND,
                  'samples': sum(len(samples) for _, samples in observations)}
        if fill:
            assert result['first_pts_ms'] == 0 and result['samples'] == 28800, result
        else:
            assert result['first_pts_ms'] == 400 and result['samples'] == 9600, result
        assert result['first_sound_ms'] == 500, result
        return result
    finally:
        pipeline.set_state(Gst.State.NULL)


print(json.dumps([measure(False), measure(True)]))
