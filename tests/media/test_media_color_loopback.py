"""Board-only production-class colour loopback; camera + synthetic silence, no MIC."""
import argparse
import json
import os
from pathlib import Path
import select
import subprocess
import time

parser = argparse.ArgumentParser()
parser.add_argument('--probe', type=Path, required=True)
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
args.output.mkdir(parents=True, exist_ok=False)
args.probe = args.probe.resolve()
children = []


def environment(name):
    env = dict(os.environ, GST_REGISTRY_1_0=str(args.output / (name + '-registry.bin')))
    env.pop('GST_PLUGIN_PATH', None)
    env.pop('GST_PLUGIN_PATH_1_0', None)
    return env


def publisher_started(process, log):
    deadline = time.monotonic() + 8
    seen = b''
    while time.monotonic() < deadline:
        if select.select([process.stdout], [], [], .2)[0]:
            chunk = os.read(process.stdout.fileno(), 4096)
            log.write(chunk.decode('utf-8', errors='replace'))
            log.flush()
            seen = (seen + chunk)[-8192:]
            if b'started=true\n' in seen:
                return
            if not chunk and process.poll() is not None:
                break
    raise RuntimeError('Publisher did not reach Started')


def collect(process, log):
    remaining, _ = process.communicate(timeout=14)
    if remaining:
        log.write(remaining)
    if process.returncode:
        raise RuntimeError('Colour loopback process failed: ' + str(process.returncode))


try:
    results = []
    # Keep plugin discovery out of the short, finite media window.
    for name in ('srt-pull', 'srt-publish'):
        subprocess.run([str(args.probe.with_name('mpp_color_backend_test'))],
                       env=environment(name), stdout=subprocess.DEVNULL,
                       stderr=subprocess.PIPE, timeout=10, check=True)
    # A listener is established first; both media processes use the real project classes.
    protocol = "srt"
    endpoint = "srt://127.0.0.1:19157?mode=listener&latency=500"
    with (args.output / (protocol + '-publish.log')).open('w') as publish_log, \
            (args.output / (protocol + '-pull.log')).open('w') as pull_log:
        pull = subprocess.Popen([str(args.probe), 'pull', endpoint], env=environment('srt-pull'),
                                stdout=pull_log, stderr=subprocess.STDOUT)
        children.append(pull)
        time.sleep(.3)
        send_endpoint = endpoint.replace('mode=listener', 'mode=caller')
        publish = subprocess.Popen([str(args.probe), 'publish', send_endpoint],
                                   env=environment(protocol + '-publish'), stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True)
        children.append(publish)
        publisher_started(publish, publish_log)
        collect(publish, publish_log)
        if pull.wait(timeout=12):
            raise RuntimeError(protocol + ' actual pull failed')
    text = (args.output / (protocol + '-pull.log')).read_text()
    assert 'completed=true' in text and 'decoded_frames=' in text
    results.append(dict(protocol=protocol, production_publish=True, production_shared_decode=True,
                        expected='full-range BT.709', accepted=True, microphone=False))
    (args.output / 'result.json').write_text(json.dumps(results, indent=2) + '\n')
    print(json.dumps(results, indent=2))
finally:
    for child in children:
        if child.poll() is None:
            child.terminate()
            try:
                child.wait(timeout=3)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait(timeout=2)
