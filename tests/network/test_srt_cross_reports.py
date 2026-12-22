"""Verify archived cross-host probe results; requires the finite LAN experiment."""
import argparse
import json
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--evidence', required=True, type=Path)
args = parser.parse_args()
summary = {'synthetic': True, 'clock_synchronized': False, 'directions': {}}
for receiver, sender in [('host', 'board'), ('board', 'host')]:
    progress = [json.loads(line) for line in
                (args.evidence / f'{sender}-send.jsonl').read_text().splitlines()]
    assert progress and len(progress) <= 400
    assert progress[-1]['stopped'] and progress[-1]['stop_ms'] <= 2000
    sequences = [item['source_sequence'] for item in progress]
    assert sequences == sorted(sequences) and sequences[-1] > 0
    reports = []
    for trial in (1, 2):
        result = json.loads((args.evidence / f'{receiver}-receive-{trial}.json').read_text())
        assert result['decoded_frames'] == 20 and result['marker_errors'] == 0
        assert 0 < result['join_source'] <= result['first_source'] <= result['last_source']
        assert result['last_source'] <= sequences[-1]
        assert result['first_frame_ms'] <= 5000 and result['stop_ms'] <= 2000
        assert result['max_lag_frames'] is None and not result['lag_measured']
        if reports:
            assert result['first_source'] > reports[-1]['last_source']
        reports.append(result)
    summary['directions'][f'{sender}_to_{receiver}'] = reports
print(json.dumps(summary, indent=2))
