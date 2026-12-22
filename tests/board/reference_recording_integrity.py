"""Fully decode board-local MP4 files and cross-check recorder metadata."""
import argparse
import json
from pathlib import Path
import re
import gi

gi.require_version('Gst', '1.0')
from gi.repository import Gst


def decode(path):
    pipeline = Gst.parse_launch(
        'filesrc name=input ! qtdemux name=demux '
        'demux. ! queue ! h265parse name=packets ! mppvideodec ! '
        'fakesink name=video sync=false async=false signal-handoffs=true '
        'demux. ! queue ! aacparse ! faad ! '
        'fakesink name=audio sync=false async=false signal-handoffs=true')
    pipeline.get_by_name('input').set_property('location', str(path))
    tracks = {'video': [], 'audio': []}
    first_keyframe, dimensions, errors = [], [], []

    def packet(_pad, info):
        buffer = info.get_buffer()
        if buffer is not None and not first_keyframe:
            first_keyframe.append(not buffer.has_flags(Gst.BufferFlags.DELTA_UNIT))
        return Gst.PadProbeReturn.OK

    def observe(_sink, buffer, pad, kind):
        stamps = tracks[kind]
        if buffer.pts == Gst.CLOCK_TIME_NONE or (stamps and buffer.pts <= stamps[-1]):
            errors.append(kind + ' PTS invalid or non-increasing')
        if len(stamps) >= 6000:
            errors.append(kind + ' analysis buffer limit exceeded')
            return
        stamps.append(buffer.pts)
        if kind == 'video' and not dimensions:
            caps = pad.get_current_caps().get_structure(0)
            dimensions.extend([caps.get_value('width'), caps.get_value('height')])

    pipeline.get_by_name('packets').get_static_pad('src').add_probe(
        Gst.PadProbeType.BUFFER, packet)
    for kind in tracks:
        pipeline.get_by_name(kind).connect('handoff', observe, kind)
    try:
        assert pipeline.set_state(Gst.State.PLAYING) != Gst.StateChangeReturn.FAILURE
        message = pipeline.get_bus().timed_pop_filtered(
            25 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
        assert message and message.type == Gst.MessageType.EOS, 'Complete decode failed'
    finally:
        pipeline.set_state(Gst.State.NULL)
    assert not errors, errors
    assert first_keyframe == [True] and dimensions == [1920, 1080]
    assert len(tracks['video']) > 1 and len(tracks['audio']) > 1
    gaps = {kind: max(b - a for a, b in zip(stamps, stamps[1:])) / Gst.MSECOND
            for kind, stamps in tracks.items()}
    assert gaps['audio'] <= 22, gaps
    video = tracks['video']
    fps = (len(video) - 1) * Gst.SECOND / (video[-1] - video[0])
    assert 55 <= fps <= 61, fps
    return {'video': len(video), 'audio': len(tracks['audio']), 'max_pts_gap_ms': gaps,
            'complete_decode': True, 'fps': fps, 'first_keyframe': True,
            'width': dimensions[0], 'height': dimensions[1]}


def verify(base, name):
    assert re.fullmatch(r'[a-z0-9-]{1,48}', name)
    case = base / name
    capture = json.loads((case / 'capture.json').read_text())
    assert capture['completed'] and capture['source_continued']
    assert capture['pcm_input_buffers'] > 0
    assert capture['pcm_gap_events'] == capture['pcm_missing_samples'] == 0
    artifact = capture['artifact']
    assert Path(artifact).name == artifact and artifact.endswith('.mp4')
    result = decode(case / 'recordings' / artifact)
    assert result['video'] == capture['encoded_video_buffers']
    assert abs(result['audio'] - capture['encoded_audio_buffers']) <= 2
    assert not list(case.rglob('*.partial'))
    result.update(case=name, artifact=artifact, pcm_gap_events=capture['pcm_gap_events'],
                  audio_inserted_samples=capture['audio_inserted_samples'])
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('base', type=Path)
    parser.add_argument('cases', nargs='+')
    arguments = parser.parse_args()
    Gst.init(None)
    results = []
    for case in arguments.cases:
        result = verify(arguments.base, case)
        results.append(result)
        print(json.dumps(result), flush=True)
    (arguments.base / 'recording-integrity.json').write_text(json.dumps(results, indent=2))


if __name__ == '__main__':
    main()