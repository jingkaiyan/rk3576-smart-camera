"""Verify committed files only; quota fixtures and failed partials are not media outputs."""
import json
from pathlib import Path
import sys
from verify_catalog_recordings import decode, Gst


def main():
    root = Path(sys.argv[1]).resolve()
    backend = json.loads((root / 'backend-1/result.json').read_text())
    gui = json.loads((root / 'gui-1/result.json').read_text())
    catalog = json.loads((root / 'catalog-1/result.json').read_text())
    assert backend['passed'] and gui['passed'] and catalog['passed']
    cases = {case['case']: case for case in backend['cases']}
    for name, reason in [('quota-denied', 'storage_quota'),
                         ('reserve-denied', 'storage_reserve'),
                         ('file-limit', 'storage_file_limit')]:
        assert not cases[name]['committed'] and cases[name]['failure_reason'] == reason
    assert cases['quota-denied']['encoded_video_buffers'] == 0
    assert cases['quota-denied']['encoded_audio_buffers'] == 0
    assert cases['quota-denied']['checked_writes'] == 0
    partial = root / 'backend-1/limit/recording-file-limit-1-1.mp4.partial'
    assert partial.stat().st_size == backend['retained_partial_bytes'] <= 128
    assert not (partial.parent / 'recording-file-limit-1-1.mp4').exists()
    assert not list((root / 'backend-1/quota').glob('recording-quota-denied*'))
    assert not list((root / 'backend-1/reserve').glob('recording-reserve-denied*'))
    for path in [root / 'backend-1/quota/recording-fixture-1-1.mp4',
                 root / 'gui-1/recording-fixture-1-1.mp4']:
        assert path.read_bytes() == b'x' * 64
    Gst.init(None)
    outputs = []
    for case, folder in [('quota-resumed', 'quota'), ('file-limit-recovered', 'limit')]:
        item = cases[case]
        path = root / 'backend-1' / folder / item['artifact']
        assert item['committed'] and not item['failure_reason']
        assert path.stat().st_size <= item['allowed_end_bytes'] <= item['file_limit_bytes']
        outputs.append(decode(path, item))
    recovered = gui['recovered']
    path = root / 'gui-1' / recovered['artifact']
    assert recovered['phase'] == 'Completed' and recovered['failure_reason'] == ''
    assert path.stat().st_size <= recovered['storage_policy']['allowed_end_bytes']
    assert recovered['catalog']['ready'] == 1 and recovered['catalog']['orphan'] == 1
    assert gui['quota_rejection']['catalog']['ready'] == 0
    assert gui['quota_status_text'].startswith('录像存储配额已达上限')
    assert gui['session']['passed'] and gui['session']['source_instances'] == 1
    outputs.append(decode(path, recovered))
    for key, folder in [('valid', 'valid'), ('broken_index', 'broken-index'),
                        ('resumed', 'broken-index')]:
        item = catalog[key]
        assert item['phase'] == 'Completed' and not item['failure_reason']
        outputs.append(decode(root / 'catalog-1' / folder / item['artifact'], item))
    result = {'passed': True, 'files': outputs, 'retained_partial_bytes': partial.stat().st_size,
              'file_limit_fixture_bytes': 128, 'prior_media_preserved': True,
              'quota_rejection_encoded_video_buffers': 0,
              'same_preview_source_recovered': True, 'gui_frames': gui['session']['rendered_frames']}
    (root / 'media-integrity.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(result))


if __name__ == '__main__':
    main()
