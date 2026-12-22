"""Attribute each raw sanitizer failure separately. Never suppress or mark leaks passed."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys

parser = argparse.ArgumentParser()
parser.add_argument("build", type=Path)
parser.add_argument("baseline", type=Path, help="raw ctest --output-on-failure log")
parser.add_argument("out", type=Path, help="fresh report directory")
args = parser.parse_args()
out = args.out.resolve()
out.mkdir(parents=True, exist_ok=False)
names = re.findall(r"^\s*\d+/\d+ Test\s+#\d+:\s+(\w+).*?\*\*\*Failed",
                   args.baseline.read_text(), re.M)
if not names:
    sys.exit("No failed tests in input")
rows = []
for name in names:
    path = out / name
    path.mkdir()
    env = dict(os.environ, ASAN_OPTIONS=f"log_path={path}/asan:detect_leaks=1",
               LSAN_OPTIONS="", UBSAN_OPTIONS="halt_on_error=1")
    with (path/"run.log").open("w") as log:
        proc = subprocess.run(["ctest","--test-dir",args.build,"-R","^"+name+"$",
                               "--no-tests=error","--output-on-failure"],
                              stdout=log, stderr=subprocess.STDOUT, env=env)
    data = "\n".join(f.read_text() for f in path.glob("asan.*"))
    sites = re.findall(r"^\s*#1\s+0x\w+\s+(.*)",data,re.M)
    row = dict(test=name, exit=proc.returncode,
               glib=sum("in g_malloc " in s for s in sites),
               x265=sum("x265::x265_malloc" in s for s in sites),
               other=[s for s in sites if not any(x in s for x in ("in g_malloc ","x265::x265_malloc"))],
               summary=re.findall(r"SUMMARY: .*",data))
    rows.append(row)
    (out/"results.json").write_text(json.dumps(rows,indent=2))
    print(name, row["exit"], row["glib"], row["x265"],len(row["other"]),flush=True)
sys.exit(int(any(row["exit"] or row["summary"] for row in rows)))
