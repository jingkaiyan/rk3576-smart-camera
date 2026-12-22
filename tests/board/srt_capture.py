"""GStreamer SRT listener and IDR-aligned healthy-window evidence capture."""
import threading
import time
import gi
gi.require_version('Gst', '1.0')
from gi.repository import Gst

Gst.init(None)


class SrtCapture:
    def __init__(self, port, output):
        self.port = port
        self.output = output
        self.capture = False
        self.file = None
        self.parameters = {}
        self.frames = 0
        self.healthy_frames = 0
        self.errors = []
        self.restarts = 0
        self.last_sample_at = 0.
        self.capture_samples = 0
        self.nal_types = {}
        self.running = True
        self.pipeline = None
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def sample(self, sink):
        sample = sink.emit('pull-sample')
        buffer = sample.get_buffer()
        self.frames += 1
        self.last_sample_at = time.monotonic()
        if self.capture:
            self.capture_samples += 1
            data = buffer.extract_dup(0, buffer.get_size())
            if self.file is None:
                # h265parse config-interval=-1 repeats VPS/SPS/PPS in an IDR AU.
                nals = data.replace(b'\x00\x00\x00\x01', b'\x00\x00\x01').split(b'\x00\x00\x01')
                types = {(chunk[0] >> 1) & 63 for chunk in nals if chunk}
                for kind in types:
                    self.nal_types[kind] = self.nal_types.get(kind, 0) + 1
                for chunk in nals:
                    if chunk and (chunk[0] >> 1) & 63 in (32, 33, 34):
                        self.parameters[(chunk[0] >> 1) & 63] = b'\x00\x00\x00\x01' + chunk
                if not types.intersection((19, 20)) or not {32, 33, 34}.issubset(self.parameters):
                    return Gst.FlowReturn.OK
                self.file = self.output.open('wb')
                self.healthy_frames = 0
                self.file.write(self.parameters[32] + self.parameters[33] + self.parameters[34])
            self.file.write(data)
            self.healthy_frames += 1
        return Gst.FlowReturn.OK

    def run(self):
        while self.running:
            supports_reuse = Gst.ElementFactory.make('srtsrc').find_property('keep-listening') is not None
            # Each new publisher is a new TS epoch. Reusing a listener without
            # resetting demux/parser can retain the disconnected stream's state.
            reuse = 'keep-listening=false ' if supports_reuse else ''
            changed = threading.Event()
            caller = {'socket': None}
            def added(source, socket, address, owner=caller, reset=changed):
                if owner['socket'] is not None and owner['socket'] != socket:
                    reset.set()
                owner['socket'] = socket
            def removed(source, socket, address, reset=changed):
                reset.set()
            self.pipeline = Gst.parse_launch(
                f'srtsrc name=source uri="srt://127.0.0.1:{self.port}?mode=listener&latency=300" '
                + reuse + 'poll-timeout=100 ! tsdemux name=d '
                'd. ! video/x-h265 ! h265parse config-interval=-1 ! '
                'video/x-h265,stream-format=byte-stream,alignment=au ! '
                'appsink name=frames emit-signals=true sync=false max-buffers=8 drop=false')
            source = self.pipeline.get_by_name('source')
            source.set_property('poll-timeout', 100)
            source.connect('caller-added', added)
            source.connect('caller-removed', removed)
            sink = self.pipeline.get_by_name('frames')
            sink.connect('new-sample', self.sample)
            self.pipeline.set_state(Gst.State.PLAYING)
            self.restarts += 1
            if self.file:
                self.file.close()
                self.file = None
            self.parameters.clear()
            opened_at = time.monotonic()
            initial_frames = self.frames
            bus = self.pipeline.get_bus()
            while self.running:
                if changed.is_set():
                    break
                message = bus.timed_pop_filtered(100 * Gst.MSECOND, Gst.MessageType.ERROR | Gst.MessageType.EOS)
                deadline = 2 if self.frames > initial_frames else 10
                if not message and time.monotonic() - max(opened_at, self.last_sample_at) > deadline:
                    self.errors.append('Listener made no frame progress for %s seconds' % deadline)
                    break
                if message:
                    if message.type == Gst.MessageType.ERROR:
                        error, _ = message.parse_error()
                        self.errors.append(error.message)
                    break
            self.pipeline.set_state(Gst.State.NULL)
            self.pipeline = None
            if self.running:
                time.sleep(.1)

    def close(self):
        self.running = False
        self.thread.join(timeout=5)
        if self.thread.is_alive():
            raise RuntimeError('SRT capture did not stop')
        if self.file:
            self.file.close()
