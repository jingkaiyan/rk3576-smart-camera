"""Independently verify exported bytes, durable results and complete media decode."""
import hashlib
import json
from pathlib import Path
import sqlite3
import sys

from verify_catalog_recordings import decode
from verify_recording_delete import main as verify_prior_contracts


def digest(path):
    checksum = hashlib.sha256()
    with path.open('rb') as source:
        for block in iter(lambda: source.read(65536), b''):
            checksum.update(block)
    return checksum.hexdigest()


def main():
    verify_prior_contracts()
    root = Path(sys.argv[1]).resolve()
    result = json.loads((root / 'export-final/result.json').read_text())
    assert result['passed'] and result['session']['passed']
    assert result['session']['source_instances'] == 1
    assert not result['camera_opened'] and not result['microphone_opened']
    assert result['source_deleted_after_export'] and result['stale_open_cancelled']
    for name in ['completed', 'recovered']:
        state = result[name]
        output = Path(state['target'])
        assert state['phase'] == 'Completed' and state['published']
        assert not state['active'] and not state['partial_retained']
        assert state['copied'] == state['verified'] == state['size'] == output.stat().st_size
        assert digest(output) == state['sha256'] == result['sha256']
    for name, phase, reason in [('collision', 'Failed', 'target_exists'),
                                ('cancelled', 'Cancelled', 'cancelled'),
                                ('changed', 'Failed', 'source_unavailable'),
                                ('linked', 'Failed', 'directory_unavailable')]:
        assert result[name]['phase'] == phase and result[name]['reason'] == reason
        assert not result[name]['published'] and not result[name]['active']
    fixture = root / 'export-final'
    artifact = result['sample']['artifact']
    assert not (fixture / 'media' / artifact).exists()
    for directory in ['cancelled', 'stale', 'rejected', 'outside']:
        assert not (fixture / directory / artifact).exists()
    assert not list(fixture.rglob('.export-*.partial'))
    with sqlite3.connect((fixture / 'media/.recordings.sqlite3').as_uri() + '?mode=ro', uri=True) as db:
        assert db.execute('SELECT count(*) FROM recordings').fetchone()[0] == 0
    report = json.loads((root / 'deletion-integrity.json').read_text())
    report['files'].append(decode(Path(result['completed']['target']), result['sample']))
    report.update(export_passed=True, independent_sha256=result['sha256'],
                  export_staging=result['completed']['staging'],
                  export_copies_verified=2, original_deleted_copy_intact=True,
                  export_preview_source_instances=1)
    (root / 'export-integrity.json').write_text(json.dumps(report, indent=2))
    print(json.dumps(report))


if __name__ == '__main__':
    main()
