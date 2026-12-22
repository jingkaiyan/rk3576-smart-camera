"""Estimate phone minus board wall time. Requires an already trusted SSH host and one ADB phone."""
import argparse
import re
import statistics
import subprocess
import time
from pathlib import Path


def sample(cmd,scale):
    with subprocess.Popen(cmd,stdout=subprocess.PIPE,stdin=subprocess.PIPE,text=True) as process:
        samples=[]
        try:
            for _ in range(14):
                begin=time.time_ns()/1e6
                process.stdin.write("sample\n")
                process.stdin.flush()
                stamp=float(process.stdout.readline().split()[0])*scale
                end=time.time_ns()/1e6
                samples.append((end-begin,stamp-(begin+end)/2))
        finally:
            process.stdin.close()
    return min(samples[2:])


def main():
    p=argparse.ArgumentParser()
    p.add_argument("board_log",type=Path)
    p.add_argument("ssh_host")
    p.add_argument("--adb",default="adb")
    args=p.parse_args()
    pairs=re.findall(r"mono_us=(\d+) wall_us=(\d+)",args.board_log.read_text())
    if not pairs:
        p.error("no K7 monotonic timestamps")
    offset=statistics.median((int(wall)-int(mono))/1000 for mono,wall in pairs[-100:])
    r,u=sample(["ssh","-o","BatchMode=yes","-o","ConnectTimeout=5","-o","StrictHostKeyChecking=yes",
                "--",args.ssh_host,"while read a;do cat /proc/uptime;done"],1000)
    a,v=sample([args.adb,"shell","-T","while read a;do date +%s%3N;done"],1)
    # /proc/uptime truncates centiseconds. Assume the board did not suspend
    # between calibration and trace. This uncertainty excludes wall clock drift.
    print("skew_ms",round(v-u-offset-5,2),"sampling_error_ms",round((a+r)/2+6,2))


if __name__=="__main__":
    main()
