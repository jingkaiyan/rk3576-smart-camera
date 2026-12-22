#!/bin/bash
set -euo pipefail
umask 077
export PATH=$PWD/build/bsp-sdk/rootfs-display-out/host/sbin:$PATH
cd build/f12
(cd ../e2; sha256sum -c release.sha256)
test "$(sha256sum root.ext4 | cut -d" " -f1)" = "$(gzip -dc ../e2/release.ext4.gz |sha256sum | cut -d" " -f1)"
test -e hostkey || ssh-keygen -q -t ed25519 -N '' -f hostkey
echo "192.168.0.166 $(cat hostkey.pub)" >test_hosts
for slot in a b r;do
    case $slot in a) part=6;;b) part=7;;r) part=8;;esac
    uuid=$(sed -n "s|^/dev/mmcblk1p$part .*uuid=\\([^,]*\\),.*|\\1|p" ../yocto-layout/release/layout.sfdisk)
    test "${#uuid}" = 36
    printf 'PARTUUID=%s / ext4 defaults 0 0\nproc /proc proc defaults 0 0\ndevpts /dev/pts devpts mode=0620,ptmxmode=0666,gid=5 0 0\ntmpfs /tmp tmpfs defaults,nosuid,nodev 0 0\n' "${uuid,,}" >fstab
    echo "$slot" >slot
    echo "e2-f12-$slot" >release
    file="root-$slot.img"
    cp --sparse=always root.ext4 "$file"
    tune2fs -U random -L "f12-$slot" "$file"
    {
      echo 'rm /etc/fstab'
      echo 'write fstab /etc/fstab'
      echo 'write slot /etc/k7-slot'
      echo 'write release /etc/k7-release-id'
      echo 'write hostkey /etc/ssh/ssh_host_ed25519_key'
      echo 'write hostkey.pub /etc/ssh/ssh_host_ed25519_key.pub'
      echo 'set_inode_field /etc/ssh/ssh_host_ed25519_key uid 0'
      echo 'set_inode_field /etc/ssh/ssh_host_ed25519_key gid 0'
      echo 'rm /usr/sbin/k7-system-slot'
      echo 'rm /opt/rk3576/bin/k7-camera-boot-mode'
      for u in k7-tail k7-srt-udp@34610 k7-srt-udp@34611 k7-srt-udp@34612 rk3576-signal rk3576-srt-control rk3576-srt-direct rk3576-srt-link; do echo "rm /etc/systemd/system/multi-user.target.wants/$u.service";done
    } |debugfs -w -f - "$file" >"debug-$slot.log"
    test "$(debugfs -R 'cat /etc/k7-slot' "$file" 2>/dev/null)" = "$slot"
    e2fsck -fn "$file"
done
mkdir -p data/{boot,device}
echo preview >data/device/startup-profile
truncate -s 256M data.img
mkfs.ext4 -qF -d data -L f12-data data.img
truncate -s 31914983424 layout.img
sed -e '/^device:/d' -e 's@^/dev/mmcblk1p[0-9]* : @@' -e 's/36674561/35625984/' ../yocto-layout/release/layout.sfdisk >layout
cat >>layout <<'END'
start=61283328, size=131072, name="boot_b"
start=61414400, size=8192, name="k7ctrl"
start=61422592, size=131072, name="hdr_a"
start=61553664, size=131072, name="hdr_b"
END
sfdisk --no-reread layout.img <layout
sgdisk -v layout.img
