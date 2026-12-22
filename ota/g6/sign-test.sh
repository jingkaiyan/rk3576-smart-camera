#!/bin/bash
# Ephemeral authority. No real device trust, no deployment.
set -euo pipefail
umask 077
base=$PWD
o=$(realpath "${K7_OTA_TEST_DIR:-$base/build/g6}")
r=$base/build/f14/hostbuild/rauc
src=$base/bsp/meta-rk3576-product/recipes-core
tmp=$(mktemp -d "$o/sign.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
export HOME=$tmp TMPDIR=$tmp
cd "$tmp"
openssl ecparam -name prime256v1 -genkey -noout -out device.key
id=$(openssl pkey -in device.key -pubout -outform DER | sha256sum|cut -c1-32)
openssl req -new -subj "/CN=k7-$id" -key device.key -out device.csr
python3 "$base/ota/f15/lab-pki.py" .
python3 -B "$base/ota/g6/profile-test.py"
sign=$tmp/.local/share/k7-f15-lab/signer
mkdir tiny
head -c 16384 /dev/urandom >tiny/rootfs.img
printf '[update]\ncompatible=kickpi-k7-f13\nversion=1.14.0\n[bundle]\nformat=verity\n[image.rootfs]\nfilename=rootfs.img\n' >tiny/manifest.raucm
bundle(){
 "$r" bundle --cert="$sign/$1.crt" --key="$sign/$1.key" --mksquashfs-args="-processors 2" "$2" "$3"
}
for name in a b c x;do bundle "$name" tiny "$name.raucb";done
sed -e "s@/data/rauc/pki@$tmp/pki@g;s@/etc/rauc/initial@$tmp/1@g;s@/etc/rauc/policy.pub@$tmp/policy.pub@g;s@/run/k7-system-slot.lock@$tmp/lock@g" \
 -e '/mountinfo/d;s/^k7state=.*/k7state="trial=- left=0 trial_boot=0 valid=11"/' "$src/k7-ota/files/k7-trust" >trust
check(){
 if "$r" info --keyring="$tmp/pki/current/ring.pem" --confopt=keyring:check-crl=true --confopt=keyring:check-purpose=codesign "$1.raucb" >info 2>&1;then
    test "$2" = yes || { cat info;exit 1; }
 else
    test "$2" = no || { cat info;exit 1; }
    grep -Eq 'revoked|issuer|certificate verify' info || { cat info;exit 1; }
 fi
}
sh trust "$tmp/1"
check a yes;check b no;check x no
sh trust 2
check a yes;check b yes;check c yes
cp -r 3 bad;echo invalid >>bad/ring.pem
if sh trust bad 2>/dev/null;then exit 1;fi
sh trust 3
check a no;check b no;check c yes
sh trust 4
if sh trust 2 2>/dev/null;then exit 1;fi
check a no;check b no;check c yes;check x no
echo "PASS trust 1-4, old/new, revocation, untrusted, tampered, replay"
if [[ ${1:-} == full ]];then
  dir=$o/artifacts/k7-unsigned
  (cd "$dir";sha256sum -c SHA256SUMS)
  mkdir "$tmp/output"
  mkdir -p .local/share/k7-f16-lab
  openssl ecparam -name prime256v1 -genkey -noout -out .local/share/k7-f16-lab/manifest.key
  openssl pkey -in .local/share/k7-f16-lab/manifest.key -pubout -out output/manifest.pub
  cp 4/ring.pem "$tmp/output/"
  for slot in a b;do
    bundle c "$dir/$slot" "$slot-full.raucb"
    check "$slot-full" yes
    version=$(sed -n 's/^version=//p' "$dir/$slot/manifest.raucm")
    [[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
    grep -F -- "$version" info
    mv "$slot-full.raucb" output/
    (cd output;python3 "$base/ota/f17/index.py" "$slot-full.raucb")
  done
  (cd output;sha256sum *.raucb ring.pem manifest.pub *.idx >SHA256SUMS)
  test ! -e "$o/test-only"
  mv output "$o/test-only"
fi
