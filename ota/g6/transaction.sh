#!/bin/bash
set -euo pipefail
root=$PWD/bsp/meta-rk3576-product
work=$(mktemp -d "$PWD/build/g6/transaction.XXXXXX")
trap 'rm -rf "$work"' EXIT
cd "$work"
source "$root/recipes-apps/camera/files/transaction"
status(){ echo "active=linear-$1 confirmed=linear-$1 trial=- left=0 generation=$2 boot=$2 trial_boot=0 valid=11"; }
k7-bootctl(){ status a 9; }
sha=$(printf %064d 1)
next=1.14.0
size=100
begin_install
old=$(cat state)
phase=installing
(sync(){ exit 99; }; save_state) && exit 1 || [[ $? == 99 ]]
[[ $(cat state) == "$old" ]]
save_state
classify "$(status a 9)" 1.13.0
[[ $result == interrupted ]]
classify "$(status a 14)" 1.13.0
[[ $result == rollback ]]
classify "$(status b 12)" 1.13.0
[[ $result == pending ]]
classify "$(status b 12)" "$next"
[[ $result == confirmed ]]
classify "" "$next"
[[ $result == pending ]]
classify "$(status b 12|sed 's/valid=11/valid=10/')" "$next"
[[ $result == pending ]]
version=$next
busy=1
k7-bootctl(){ status b 12; }
reconcile
[[ $busy == 0 && $(cat report-$sha) == confirmed && $(cut -d' ' -f1 state) == confirmed ]]
echo "PASS transaction before rename, interrupted, rollback, inconsistent, confirmed, report durable"
truncate -s 4194304 ctrl
slot=a; disk=sdtest; mkdir -p sys/sdtestp11; echo 8192 >sys/sdtestp11/size
sed -n '/^rescue() {/,/^}/p' "$root/recipes-bsp/k7-fit/files/init.in" |
 sed 's@/run/k7-error@error@;s@/dev/k7-control@ctrl@g;s/-b ctrl/-f ctrl/;s@/proc/cmdline@cmdline@;s|/sys/class/block/|sys/|;s/reboot -f/return 0/' >rescue.sh
source rescue.sh
echo 'k7.ab=4 k7.trial=1' >cmdline
rescue mount
cmp -n 4194304 ctrl /dev/zero
echo 'k7.ab=5 k7.trial=0' >cmdline
rescue mount
cmp -n 131072 ctrl /dev/zero
dd if=ctrl bs=512 skip=256 count=1 status=none | grep -a '^K7ROOT 5 a$' >/dev/null
echo "PASS init rescue marker, only confirmed, no A/B sector changes"
v=$root/recipes-core/k7-ota/files/k7-version-check
sh "$v" 1.14.0 1.13.0 1.12.1
for version in 1.13.0 1.12.1 1.014.0 1.14;do
 if sh "$v" "$version" 1.13.0 1.12.1 2>/dev/null;then exit 1;fi
done
echo "PASS floor, same, older, invalid version"
