#!/bin/bash
set -euo pipefail
d=$PWD/build/f15
sign=$HOME/.local/share/k7-f15-lab/signer
mkdir -p "$d/probes"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/manifest.raucm" "$tmp/wrong.img";rmdir "$tmp"' EXIT
cp build/f14/probe/wrong.img "$tmp/"
for spec in a b c x old same;do
    key=$spec
    version=1.5.0
    case $spec in old) key=c;version=1.3.99;; same) key=c;version=1.4.0;; esac
    sed "s/version=.*/version=$version/" build/f14/probe/manifest.raucm >"$tmp/manifest.raucm"
    build/f14/hostbuild/rauc bundle --cert="$sign/$key.crt" --key="$sign/$key.key" --mksquashfs-args="-comp gzip -processors 2" "$tmp" "$d/probes/$spec.raucb"
done
