#!/bin/bash
# Run from the Ubuntu project root on the delivered FITs, before signing.
set -euo pipefail
art=$(realpath "$1")
export PYTHONDONTWRITEBYTECODE=1 PYTHONPATH=$PWD/bsp/meta-rk3576-product/recipes-bsp/k7-fit/files
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for f in "$art"/{linear,hdr}-{a,b}.img;do
 dir=$tmp/$(basename "$f")
 mkdir "$dir"
 python3 - "$f" <<'PY' | gzip -dc | (cd "$dir"; cpio --quiet --no-absolute-filenames -id)
import sys
from pathlib import Path
from bsp_fdt import cells,parse
data=Path(sys.argv[1]).read_bytes()
n=parse(data)[0]['/images/ramdisk']
start,size=[cells(n[k])[0] for k in ('data-position','data-size')]
sys.stdout.buffer.write(data[start:start+size])
PY
 echo "$f"
 bash ota/g6/init-test.sh "$dir"
done
