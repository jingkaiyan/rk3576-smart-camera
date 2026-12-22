"""Separate-process transport/DataSharing/loan and bounded slow-reader checks."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--probe', required=True)
    parser.add_argument('--work', required=True)
    args = parser.parse_args()
    work = Path(args.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    results = {}
    with tempfile.TemporaryDirectory(prefix='memory-', dir=work) as temporary:
        for mode in ['udp', 'best', 'mismatch', 'shm', 'sharing', 'loan']:
            folder = Path(temporary) / mode
            folder.mkdir(mode=0o700)
            with (work / (mode + '-reader.log')).open('w') as a, \
                 (work / (mode + '-writer.log')).open('w') as b:
                reader = subprocess.Popen([args.probe, mode, 'reader', str(folder)],
                                          stdout=a, stderr=subprocess.STDOUT)
                writer = subprocess.Popen([args.probe, mode, 'writer', str(folder)],
                                          stdout=b, stderr=subprocess.STDOUT)
                try:
                    w = writer.wait(timeout=25)
                    r = reader.wait(timeout=25)
                    assert w == r == 0, (mode, w, r)
                    output = json.loads((folder / 'writer.json').read_text())
                    incoming = json.loads((folder / 'reader.json').read_text())
                    assert output['passed'] and incoming['passed']
                    if mode == 'mismatch':
                        assert output['incompatible_reliability_events'] > 0
                        assert incoming['incompatible_reliability_events'] > 0
                    else:
                        assert incoming['slow_reader_samples'] <= 4
                        assert incoming['after_drain_received'] == 999
                    if mode == 'loan':
                        assert output['serialization_calls'] == 0
                        assert output['exhausted_and_returned_loans'] > 0
                        assert incoming['reader_loan_returned']
                    elif mode in ('udp', 'shm'):
                        assert output['serialization_calls'] > 0
                    results[mode] = dict(writer_pid=writer.pid, reader_pid=reader.pid,
                                         writer=output, reader=incoming)
                finally:
                    for process in (writer, reader):
                        if process.poll() is None:
                            process.kill()
                            process.wait(timeout=3)
    result = dict(passed=True, profiles=results,
                  scope='DDS sample memory only; no DMA-BUF or whole-media zero-copy claim')
    (work / 'memory-result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(result))


if __name__ == '__main__':
    main()
