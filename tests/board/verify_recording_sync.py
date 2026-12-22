"""Full recording decode plus three content markers compared with the same reference."""
import argparse
import json
from pathlib import Path
from inspect_recording_markers import inspect
from verify_recording import verify


def compare(recording, reference):
    decoded = verify(recording)
    observed = inspect(recording)
    baseline = inspect(reference)
    if any(len(x['audio_minus_video_ms']) != 3 for x in (observed, baseline)):
        raise ValueError('Exactly three flash/tone pairs are required')
    errors = [actual - expected for actual, expected in
              zip(observed['audio_minus_video_ms'], baseline['audio_minus_video_ms'])]
    # 30 fps video quantization plus up to 5 ms audio observation windows.
    if max(abs(error) for error in errors) > 40:
        raise ValueError('Content offset changed by more than 40 ms: ' + repr(errors))
    for key in ('video_markers_ms', 'audio_markers_ms'):
        for first, second in zip(observed[key], observed[key][1:]):
            if abs(second - first - 2000) > 40:
                raise ValueError('Content cadence was not preserved')
    drift = observed['audio_minus_video_ms'][-1] - observed['audio_minus_video_ms'][0]
    if abs(drift) > 40:
        raise ValueError('Content offset changed within the recording')
    return {'passed': True, 'scope': 'three synthetic content pairs; not physical lip sync',
            'decode': decoded, 'observed': observed, 'reference': baseline,
            'change_from_reference_ms': errors, 'first_to_last_change_ms': drift}


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('recording', type=Path)
    parser.add_argument('--reference', required=True, type=Path)
    args = parser.parse_args()
    print(json.dumps(compare(args.recording, args.reference)))
