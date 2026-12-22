#!/bin/bash
# Run the actual initramfs shell and applets. Only mock device files and reboot.
set -euo pipefail
rd=$(realpath "$1")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
mkdir -p sys/mmcblk2p11 tools
for cmd in cat dd sync;do
 printf '#!/bin/sh\nexec /usr/bin/qemu-aarch64 -L "%s" "%s/bin/%s" "$@"\n' "$rd" "$rd" "$cmd" >tools/$cmd
 chmod +x tools/$cmd
done
sed -n '/^rescue() {/,/^}/p' "$rd/init" |sed 's@/run/k7-error@error@;s@/dev/k7-control@ctrl@g;s/-b ctrl/-f ctrl/;s@/proc/cmdline@cmdline@;s@/sys/class/block/@sys/@;s/reboot -f/return 0/' >test
echo 'disk=/dev/mmcblk2; slot=$1; rescue mismatch' >>test
for case in '8192 1 b' '8191 0 a' '8192 0 a' '8192 0 b';do
 read -r size trial slot <<<"$case"
 echo "$size" >sys/mmcblk2p11/size
 echo "k7.ab=94 k7.trial=$trial" >cmdline
 truncate -s0 ctrl
 truncate -s4194304 ctrl
 PATH=$tmp/tools /usr/bin/qemu-aarch64 -L "$rd" "$rd/bin/sh" test "$slot"
 truncate -s0 expected
 truncate -s4194304 expected
 if [[ $trial == 0 && $size == 8192 ]];then
 printf 'K7ROOT 94 %s\n' "$slot"|dd of=expected bs=512 seek=256 conv=notrunc status=none
 fi
 cmp expected ctrl
 echo "PASS $case"
done
