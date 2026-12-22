"""Controlled Unix peer: READ whitelist, framing, fragmentation and total deadlines."""
import argparse
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import threading
import time

parser = argparse.ArgumentParser()
parser.add_argument('--binary', required=True)
args = parser.parse_args()
magic = b'R\xaa\xffK'
paths = {
    'version': '/uapi/0/ver_uapi/ver_info', 'mode': '/uapi/0/system/work_mode',
    'scene': '/uapi/0/system/scene', 'exposure': '/uapi/0/ae_uapi/queryExpInfo',
    'awb-mode': '/uapi/0/awb_uapi/mode', 'awb-gain': '/uapi/0/awb_uapi/wbgain',
    'awb-result': '/uapi/0/measure_info/wb_log/info/awb_strategy_result',
    'btnr': '/uapi/0/btnr_uapi/info', 'ynr': '/uapi/0/ynr_uapi/info',
    'cnr': '/uapi/0/cnr_uapi/info', 'sharp': '/uapi/0/sharp_uapi/info',
    'csm': '/uapi/0/csm_uapi/info', 'ccm': '/uapi/0/ccm_uapi/info',
    'lsc': '/uapi/0/lsc_uapi/info'}


def exact(connection, size):
    data = b''
    while len(data) < size:
        part = connection.recv(size - len(data))
        assert part, 'request truncated'
        data += part
    return data


def request(connection, query, sequence):
    header = struct.unpack('<4sIIIII', exact(connection, 24))
    tag, command, status, seq, size, length = header
    assert (tag, command, status, seq) == (magic, 1, 0, sequence), header
    assert 0 < size < 256 and length == size, header
    payload = json.loads(exact(connection, size))
    assert payload == [{'op': 'get', 'path': paths[query]}], payload
    assert exact(connection, 4) == bytes(4)


def reply(sequence=1, payload=None, note='ok', **changed):
    if payload is None:
        payload = json.dumps([{'path': paths['version'], 'value': {'aiq_ver': 'fixture'}}]).encode()
    header = dict(tag=magic, command=1, status=0xff00, seq=sequence,
                  size=len(payload), total=len(payload) + 156)
    header.update(changed)
    return struct.pack('<4sIIIII', *header.values()) + note.encode().ljust(128, b'\0') + payload + bytes(4)


with tempfile.TemporaryDirectory(prefix='rk3576-aiq-') as temporary:
    endpoint = str(Path(temporary) / 'peer.sock')

    def exercise(handler, extra=(), expected=0):
        failures = []
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
            listener.bind(endpoint)
            listener.listen(1)
            listener.settimeout(2)

            def serve():
                try:
                    connection, _ = listener.accept()
                    with connection:
                        connection.settimeout(1)
                        handler(connection)
                except (BrokenPipeError, ConnectionResetError):
                    pass  # Expected when malformed/late frames poison the client.
                except Exception as error:
                    failures.append(error)

            worker = threading.Thread(target=serve)
            worker.start()
            started = time.monotonic()
            process = subprocess.run([args.binary, '--socket', endpoint, '--timeout-ms', '250',
                                      '--queries', 'version', *extra],
                                     text=True, capture_output=True, timeout=3)
            elapsed = time.monotonic() - started
            worker.join(timeout=2)
            assert not worker.is_alive() and not failures, failures
            assert process.returncode == expected, process.stdout + process.stderr
            document = json.loads(process.stdout) if process.stdout else None
        Path(endpoint).unlink()
        return document, elapsed

    def fragmented(connection):
        request(connection, 'version', 1)
        wire = reply()
        for offset in range(0, len(wire), 3):
            connection.sendall(wire[offset:offset + 3])

    result, _ = exercise(fragmented)
    assert result['read_only'] and result['transport_batch_complete']
    assert not result['atomic_snapshot'] and not result['payload_schema_checked']
    assert result['deadline_scope'] == 'connection_and_batch'
    assert result['peer_uid'] == os.getuid() and result['queries'][0]['vendor_status'] == 0xff00
    assert json.loads(result['queries'][0]['reply_json'])[0]['value']['aiq_ver'] == 'fixture'

    def batch(connection):
        for sequence, (query, path) in enumerate(paths.items(), 1):
            request(connection, query, sequence)
            payload = json.dumps([{'path': path, 'value': {'fixture': True}}]).encode()
            connection.sendall(reply(sequence, payload))

    result, _ = exercise(batch, ['--queries', ','.join(paths)])
    assert len(result['queries']) == 14 and result['all_payloads_present']
    assert [entry['sequence'] for entry in result['queries']] == list(range(1, 15))

    for bad in ({'tag': b'FAIL'}, {'command': 0}, {'seq': 99}, {'status': 0xff01},
                {'size': 65537, 'total': 65693}, {'total': 28}):
        def invalid(connection, fields=bad):
            request(connection, 'version', 1)
            connection.sendall(reply(**fields))
        result, _ = exercise(invalid, ['--queries', 'version,sharp'], expected=1)
        assert not result['transport_batch_complete'] and not result['queries']

    for cut in (9, 25, 153):
        def truncated(connection, count=cut):
            request(connection, 'version', 1)
            connection.sendall(reply()[:count])
        result, _ = exercise(truncated, expected=1)
        assert not result['transport_batch_complete']

    def empty(connection):
        request(connection, 'version', 1)
        connection.sendall(reply(payload=b'', note='unsupported fixture'))
    result, _ = exercise(empty, expected=2)
    assert result['transport_batch_complete'] and not result['all_payloads_present']

    def slow(connection):
        request(connection, 'version', 1)
        for byte in reply()[:24]:
            connection.sendall(bytes([byte]))
            time.sleep(.04)
    result, elapsed = exercise(slow, expected=1)
    assert elapsed < .8 and 'deadline' in result['transport_error'], (elapsed, result)

    def slow_batch(connection):
        for sequence, query in enumerate(paths, 1):
            request(connection, query, sequence)
            time.sleep(.06)
            connection.sendall(reply(sequence))
    result, elapsed = exercise(slow_batch, ['--queries', ','.join(paths)], expected=1)
    assert elapsed < .8 and len(result['queries']) < 14, (elapsed, result)
    assert 'deadline' in result['transport_error']

    def mismatched_peer(connection):
        assert connection.recv(1) == b'', 'request sent before peer verification'
    exercise(mismatched_peer, ['--expect-peer-uid', str(os.getuid() + 1)], expected=1)

    # No arbitrary path/JSON/WRITE interface, and validation precedes connect.
    for extra in (['--queries', 'set'], ['--queries', 'version,version'],
                  ['--queries', 'version,'], ['--command', '0'], ['--json', '{}'],
                  ['--timeout-ms', '0'], ['--timeout-ms', '10001']):
        process = subprocess.run([args.binary, '--socket', endpoint, *extra],
                                 text=True, capture_output=True, timeout=2)
        assert process.returncode == 1 and not process.stdout

print('RKAIQ READ whitelist, persistent batch, bounds, EOF and total-deadline contracts passed')
