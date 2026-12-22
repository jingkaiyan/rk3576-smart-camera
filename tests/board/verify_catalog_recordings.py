"""Independent full decode and read-only SQLite checks for the Qt storage fixture."""
import json
from pathlib import Path
import sqlite3
import stat
import sys
import gi

gi.require_version('Gst', '1.0')
from gi.repository import Gst


def decode(path, expected):
    graph = Gst.parse_launch(
        'filesrc name=input ! qtdemux name=demux '
        'demux. ! queue ! h265parse name=packets ! mppvideodec ! '
        'fakesink name=video sync=false async=false signal-handoffs=true '
        'demux. ! queue ! aacparse ! faad ! '
        'fakesink name=audio sync=false async=false signal-handoffs=true')
    graph.get_by_name('input').set_property('location', str(path))
    tracks = {'video': [], 'audio': []}
    first_keyframe, dimensions = [], []

    def packet(_pad, info):
        buffer = info.get_buffer()
        if buffer is not None and not first_keyframe:
            first_keyframe.append(not buffer.has_flags(Gst.BufferFlags.DELTA_UNIT))
        return Gst.PadProbeReturn.OK

    def observe(_sink, buffer, pad, kind):
        if len(tracks[kind]) < 6000:
            tracks[kind].append(buffer.pts)
        if kind == 'video' and not dimensions:
            shape = pad.get_current_caps().get_structure(0)
            dimensions.extend([shape.get_value('width'), shape.get_value('height')])

    graph.get_by_name('packets').get_static_pad('src').add_probe(Gst.PadProbeType.BUFFER, packet)
    for kind in tracks:
        graph.get_by_name(kind).connect('handoff', observe, kind)
    try:
        assert graph.set_state(Gst.State.PLAYING) != Gst.StateChangeReturn.FAILURE
        message = graph.get_bus().timed_pop_filtered(
            20 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
        assert message and message.type == Gst.MessageType.EOS
    finally:
        graph.set_state(Gst.State.NULL)
    assert first_keyframe == [True] and dimensions == [640, 360]
    for stamps in tracks.values():
        assert 1 < len(stamps) < 6000
        assert all(value != Gst.CLOCK_TIME_NONE for value in stamps)
        assert all(a < b for a, b in zip(stamps, stamps[1:]))
    assert len(tracks['video']) == expected['encoded_video_buffers']
    assert abs(len(tracks['audio']) - expected['encoded_audio_buffers']) <= 2
    gaps = {kind: max(b - a for a, b in zip(values, values[1:])) / Gst.MSECOND
            for kind, values in tracks.items()}
    assert gaps['video'] <= 34 and gaps['audio'] <= 22
    frames = tracks['video']
    fps = (len(frames) - 1) * Gst.SECOND / (frames[-1] - frames[0])
    assert 29 <= fps <= 31
    return {'artifact': path.name, 'video_frames': len(frames),
            'audio_buffers': len(tracks['audio']), 'fps': fps,
            'complete_decode': True, 'first_keyframe': True, 'max_pts_gap_ms': gaps}


def main():
    root = Path(sys.argv[1]).resolve()
    capture = json.loads((root / 'qt-final/result.json').read_text())
    assert capture['passed']
    Gst.init(None)
    results = []
    for key, directory in [('valid', 'valid'), ('broken_index', 'broken-index'),
                           ('resumed', 'broken-index')]:
        expected = capture[key]
        assert expected['phase'] == 'Completed' and expected['failure_reason'] == ''
        assert expected['pcm_gap_events'] == expected['pcm_missing_samples'] == 0
        path = root / 'qt-final' / directory / expected['artifact']
        results.append(decode(path, expected))
    rows = {}
    for directory in ['valid', 'broken-index']:
        path = root / 'qt-final' / directory
        database = path / '.recordings.sqlite3'
        assert stat.S_IMODE(path.stat().st_mode) == 0o700
        assert stat.S_IMODE(database.stat().st_mode) == 0o600
        with sqlite3.connect(database.as_uri() + '?mode=ro', uri=True) as connection:
            entries = connection.execute('SELECT name,dev,ino,size,sec,nsec FROM recordings').fetchall()
        assert len(entries) == 1
        for name, device, inode, size, seconds, nanoseconds in entries:
            identity = (path / name).stat()
            actual_seconds, actual_ns = divmod(identity.st_mtime_ns, 1_000_000_000)
            assert (device, inode, size, seconds, nanoseconds) == (
                identity.st_dev, identity.st_ino, identity.st_size, actual_seconds, actual_ns)
        rows[directory] = [entry[0] for entry in entries]
    assert rows['valid'] == [capture['valid']['artifact']]
    assert rows['broken-index'] == [capture['resumed']['artifact']]
    assert capture['broken_index']['artifact'] not in rows['broken-index']
    assert (root / 'qt-final/broken-index/.recordings.sqlite3.corrupt').read_text() == 'not a sqlite database'
    valid = json.loads((root / 'reopen-valid.json').read_text())
    mixed = json.loads((root / 'reopen-mixed.json').read_text())
    assert valid['ready'] == 1 and valid['orphan'] == 0
    assert mixed['ready'] == 1 and mixed['orphan'] == 1
    assert not list((root / 'qt-final').rglob('*.partial'))
    report = {'passed': True, 'files': results, 'sqlite_rows': rows,
              'separate_process_reopen': True, 'corrupt_index_preserved': True,
              'unverified_orphan_promoted': False}
    (root / 'media-integrity.json').write_text(json.dumps(report, indent=2))
    print(json.dumps(report))


if __name__ == '__main__':
    main()
