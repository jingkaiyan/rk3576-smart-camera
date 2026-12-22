#!/bin/bash
# Run in the project root on Ubuntu, with third_party/vendor/g5 delivered separately.
set -euo pipefail
work=$(realpath -m "${1:?provide an empty handoff directory}")
[ ! -e "$work" ] || { echo "Destination exists" >&2; exit 1; }
layer=bsp/meta-rk3576-product
(cd third_party/vendor/g5 && sha256sum -c "../../../$layer/inputs.sha256")
mkdir -p "$work/inputs"
cp -a "$layer" "$work/"
while read -r digest f; do
    cp --reflink=auto "third_party/vendor/g5/$f" "$work/inputs/$f"
done < "$layer/inputs.sha256"
python3 "$layer/export.py" "$work/inputs/camera.tar.gz"
cd "$work"
find meta-rk3576-product inputs -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum > handoff.sha256
sha256sum -c --quiet handoff.sha256

