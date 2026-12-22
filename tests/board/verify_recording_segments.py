"""Independently decode segment media, conserve frames and inspect readonly catalog rows."""
import json
from pathlib import Path
import sqlite3
import sys
import gi

gi.require_version('Gst', '1.0')
from gi.repository import Gst


def decode(path, camera=False):
    graph = Gst.parse_launch(
        'filesrc name=input ! qtdemux name=demux '
        'demux. ! queue ! h265parse name=packets ! mppvideodec ! '
        'fakesink name=video sync=false async=false signal-handoffs=true '
        'demux. ! queue ! aacparse name=audio_packets ! faad ! '
        'fakesink name=audio sync=false async=false signal-handoffs=true')
    graph.get_by_name('input').set_property('location', str(path))
    tracks = {'video': [], 'audio': []}
    first_keyframe, dimensions, audio_packets = [], [], []

    def packet(_pad, info):
        buffer = info.get_buffer()
        if buffer is not None and not first_keyframe:
            first_keyframe.append(not buffer.has_flags(Gst.BufferFlags.DELTA_UNIT))
        return Gst.PadProbeReturn.OK

    def audio_packet(_pad, info):
        buffer = info.get_buffer()
        if buffer is not None:
            audio_packets.append(buffer.pts)
        return Gst.PadProbeReturn.OK

    def observe(_sink, buffer, pad, kind):
        tracks[kind].append((buffer.pts, buffer.duration))
        assert len(tracks[kind]) < 20000
        if kind == 'video' and not dimensions:
            shape = pad.get_current_caps().get_structure(0)
            dimensions.extend([shape.get_value('width'), shape.get_value('height')])

    graph.get_by_name('packets').get_static_pad('src').add_probe(Gst.PadProbeType.BUFFER, packet)
    graph.get_by_name('audio_packets').get_static_pad('src').add_probe(Gst.PadProbeType.BUFFER, audio_packet)
    for kind in tracks:
        graph.get_by_name(kind).connect('handoff', observe, kind)
    try:
        assert graph.set_state(Gst.State.PLAYING) != Gst.StateChangeReturn.FAILURE
        message = graph.get_bus().timed_pop_filtered(25 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
        assert message and message.type == Gst.MessageType.EOS, str(path)
    finally:
        graph.set_state(Gst.State.NULL)
    assert first_keyframe == [True]
    for stamps in tracks.values():
        assert len(stamps) > 1
        assert all(pts != Gst.CLOCK_TIME_NONE for pts, _ in stamps)
        assert all(a[0] < b[0] for a, b in zip(stamps, stamps[1:]))
    frames = tracks['video']
    interval = max(b[0]-a[0] for a, b in zip(frames, frames[1:]))
    fps = (len(frames)-1)*Gst.SECOND/(frames[-1][0]-frames[0][0])
    # Real sensor cadence can vary; conservation below checks recording loss.
    # Do not synthesize CFR timestamps or mistake sensor cadence for mux loss.
    assert 29 <= fps <= 61 if camera else 29 <= fps <= 31
    assert interval <= (34 * Gst.MSECOND if camera else Gst.SECOND/fps * 1.05)
    audio = tracks['audio']
    assert max(b[0]-a[0] for a, b in zip(audio, audio[1:])) <= 22*Gst.MSECOND
    return dict(artifact=path.name, complete_decode=True, first_keyframe=True,
                dimensions=dimensions, fps=fps, video_frames=len(frames),
                audio_buffers=len(audio), encoded_audio_packets=len(audio_packets), max_video_gap_ns=interval,
                video_span_ns=frames[-1][0]-frames[0][0]+round(Gst.SECOND/fps))


def main():
    root = Path(sys.argv[1]).resolve()
    result = json.loads((root/'result.json').read_text())
    assert result['passed'] and result['session']['passed']
    assert result['session']['source_instances'] == 1 and not result['microphone_opened']
    Gst.init(None)
    run = result['continuous']
    assert run['phase'] == 'Completed' and run['timestamp_errors'] == 0
    assert not run['segment_error'] and run['segments_completed'] >= 4
    assert not run['retention_enabled'] and run['retention_removed'] == 0
    segments = run['segments']
    assert len(segments) == run['segments_completed']
    assert all(a['end_pts'] == b['start_pts'] for a, b in zip(segments, segments[1:]))
    files = []
    for segment in segments:
        path = root/'continuous-proof'/segment['artifact']
        assert path.stat().st_size == segment['bytes']
        decoded = decode(path, result['camera_opened'])
        assert abs(decoded['video_span_ns']-(segment['end_pts']-segment['start_pts'])) <= Gst.SECOND/decoded['fps']*1.1
        files.append(decoded)
    assert sum(f['video_frames'] for f in files) == run['encoded_video_buffers']
    assert sum(f['encoded_audio_packets'] for f in files) == run['encoded_audio_buffers']
    circular = result['circular']
    assert circular['phase'] == 'Completed' and circular['segments_completed'] >= 4
    assert circular['retention_enabled'] and circular['retention_files'] == 2
    assert circular['catalog']['ready'] == 2 and circular['retention_removed'] >= 5
    expected = {s['artifact'] for s in circular['segments'][-2:]}
    media = root/'media'
    assert {p.name for p in media.glob('*.mp4')} == expected
    with sqlite3.connect((media/'.recordings.sqlite3').as_uri()+'?mode=ro', uri=True) as db:
        entries = db.execute('SELECT name,dev,ino,size,sec,nsec FROM recordings').fetchall()
        assert {row[0] for row in entries} == expected
        assert db.execute('SELECT count(*) FROM recording_deletions').fetchone()[0] == 0
    for name, device, inode, size, seconds, nanos in entries:
        actual = (media/name).stat()
        assert (device,inode,size,seconds,nanos) == (actual.st_dev,actual.st_ino,actual.st_size,*divmod(actual.st_mtime_ns,10**9))
        files.append(decode(media/name, result['camera_opened']))
    single = result['single']
    assert single['phase'] == 'Completed' and not single['continuous'] and not single['retention_enabled']
    decoded = decode(root/'switched'/single['artifact'], result['camera_opened'])
    assert decoded['video_frames'] == single['encoded_video_buffers']
    files.append(decoded)
    assert not list(root.rglob('*.partial')) and not list(root.rglob('.delete-*.pending'))
    report = dict(passed=True, camera=result['camera_opened'], source_instances=1,
                  files=files, conserved_video_frames=run['encoded_video_buffers'],
                  conserved_audio_buffers=run['encoded_audio_buffers'],
                  segments=run['segments_completed'], retained_files=2,
                  removed=circular['retention_removed'], boundary_axis='GStreamer running time',
                  default_no_purge=True, directory_change_revokes_purge=True)
    (root/'segment-integrity.json').write_text(json.dumps(report, indent=2))
    print(json.dumps(report))


if __name__ == '__main__':
    main()


