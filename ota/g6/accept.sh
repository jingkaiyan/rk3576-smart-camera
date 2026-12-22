#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"/../..
g=ota/g6
o=build/g6
l=bsp/meta-rk3576-product
export PYTHONDONTWRITEBYTECODE=1
bash "$g/test.sh"
if [[ ! -d $o/test-only ]];then bash "$g/sign-test.sh" full;fi
python3 "$g/verify-release.py"
python3 "$g/campaign.py"
bash "$g/slots.sh"
bash "$g/resources.sh"
python3 "$g/resume.py"
python3 "$l/export.py" "$o/recheck.tar.gz"
cmp "$o/camera.tar.gz" "$o/recheck.tar.gz"
grep -aq 'K7-G6 FIT' "$o/artifacts/uboot.img"
for n in transaction api job boot download;do
 bash -n "$l/recipes-apps/camera/files/$n"
 build/g5/host/bin/debugfs -R "cat /usr/sbin/k7-app-$n" "$o"/artifacts/*rootfs.ext4 2>/dev/null |
   cmp - "$l/recipes-apps/camera/files/$n"
done
(
 cd "$o"
 head -1 lab.log |sha256sum -c -
 grep -Fq 'PASS offline build verification' lab.log
 cd artifacts
 tail -3 ../lab.log |sha256sum -c -
 find . -type f ! -name SHA256SUMS -print0|LC_ALL=C sort -z|xargs -0 sha256sum >../images.sha256
)
echo 'PASS G6 offline candidate only'
