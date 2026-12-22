#!/bin/bash
# Exercise installed RAUC hooks using ordinary files only.
set -euo pipefail
o=$PWD/build/g6
w=$(mktemp -d "$o/hooks.XXXXXX")
trap 'rm -rf "$w"' EXIT
f=$PWD/build/g5/host/bin/debugfs
img=("$o"/artifacts/*rootfs.ext4)
cd "$w"
for n in k7-pre k7-post k7-version-check;do
 "$f" -R "cat /usr/sbin/$n" "${img[0]}" 2>/dev/null |
  sed -e "s@/dev/k7-system@$w/disk@g;s@/data/rauc@$w@g;s@/etc/k7-version@$w/version@g" \
      -e '/^ id=$(cat /c\ id=offline-fixture' >"$n"
 test -s "$n"
 chmod +x "$n"
done
echo '#!/bin/sh
exit 0' >k7-trust
echo '#!/bin/sh
case "$1" in --getsize64) stat -c %s "$2";; --flushbufs) exit 0;; *) exit 1;;esac' >blockdev
chmod +x blockdev k7-trust
export PATH=$w:$PATH K7_TX=$w
echo 1.13.0 >version
echo 1.13.0 >version-A
echo 1.13.0 >version-B
for slot in a b;do
 export K7_TARGET=$slot RAUC_BUNDLE_MOUNT_POINT=$o/artifacts/k7-unsigned/$slot
 if [[ $slot == a ]];then
   export RAUC_CURRENT_BOOTNAME=B;parts=(6 3 12)
 else
   export RAUC_CURRENT_BOOTNAME=A;parts=(7 10 13)
 fi
 names=(rootfs "linear-$slot" "hdr-$slot")
 for i in 0 1 2;do
    name=${names[i]}.img
    dest=$w/diskp${parts[i]}
    ln "$RAUC_BUNDLE_MOUNT_POINT/$name" "$dest"
    sum=$(awk -v f="$slot/$name" '$2==f{print $1}' "$o/artifacts/k7-unsigned/SHA256SUMS")
    export RAUC_SLOT_CLASS_$i="${name%%[-.]*}" RAUC_IMAGE_NAME_$i="$name" RAUC_IMAGE_DIGEST_$i="$sum" RAUC_SLOT_DEVICE_$i="$dest"
 done
 export RAUC_TARGET_SLOTS="0 1 2"
 k7-pre
 if RAUC_SLOT_DEVICE_1=$w/wrong k7-pre;then exit 1;fi
 if RAUC_TARGET_SLOTS="1 2" k7-pre;then exit 1;fi
 if RAUC_TARGET_SLOTS="1 2 0" RAUC_IMAGE_DIGEST_1=damaged k7-post;then exit 1;fi
 test ! -e verified
 k7-post
 test "$(cat verified)" = "$slot"
 echo "PASS $slot pre/post, wrong target, missing root, bad readback"
 rm verified
 echo 1.13.0 >"version-${slot^^}"
done
