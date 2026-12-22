"""Loopback synthetic H.265/AAC network source; no camera, MIC or external service."""
import argparse
import os
import select
import socket
import subprocess
import tempfile
import time
from pathlib import Path

parser=argparse.ArgumentParser()
parser.add_argument('--binary',required=True)
args=parser.parse_args()
for mode in ['receive','loss']:
    with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as reservation:
        reservation.bind(('127.0.0.1',0))
        port=reservation.getsockname()[1]
    listener=f'srt://127.0.0.1:{port}?mode=listener&latency=100'
    caller=f'srt://127.0.0.1:{port}?mode=caller&latency=100'
    with tempfile.TemporaryDirectory() as directory:
        peer=None
        receiver=subprocess.Popen([args.binary,listener,mode],stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
        try:
            time.sleep(.4)
            with (Path(directory)/'sender.log').open('w') as output:
                peer=subprocess.Popen(['gst-launch-1.0','-q',
                    'videotestsrc','is-live=true','pattern=smpte','!',
                    'video/x-raw,format=I420,width=640,height=480,framerate=25/1','!',
                    'x265enc','tune=zerolatency','key-int-max=25','bitrate=700','!',
                    'h265parse','!','video/x-h265,stream-format=byte-stream,alignment=au','!',
                    'queue','!','mux.',
                    'audiotestsrc','is-live=true','wave=silence','!',
                    'audio/x-raw,format=S16LE,rate=48000,channels=1','!',
                    'voaacenc','!','aacparse','!','queue','!','mux.',
                    'mpegtsmux','name=mux','alignment=7','!',
                    'srtsink','uri='+caller,'sync=false','poll-timeout=100'],
                    stdout=output,stderr=subprocess.STDOUT)
                if mode=='loss':
                    ready=select.select([receiver.stdout],[],[],9)[0]
                    assert ready, 'Receiver did not report progress'
                    line=receiver.stdout.readline()
                    assert line.strip()=='NETWORK_RECEIVING',line
                    peer.terminate();peer.wait(timeout=5)
                stdout,stderr=receiver.communicate(timeout=12)
                assert receiver.returncode==0,(mode,stdout,stderr,(Path(directory)/'sender.log').read_text())
                assert 'PASS decoded' in stdout
                print(mode,'PASS',flush=True)
        finally:
            for process in [peer,receiver]:
                if process and process.poll() is None:
                    process.terminate()
                    try:process.wait(timeout=5)
                    except subprocess.TimeoutExpired:process.kill();process.wait()
