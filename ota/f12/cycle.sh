#!/bin/bash
set -euo pipefail
host=${HOST:-kickpi-k7.local}
remote(){
 ssh -n -o BatchMode=yes -o ConnectTimeout=4 -o ServerAliveInterval=4 -o ServerAliveCountMax=2 -o StrictHostKeyChecking=yes -o UserKnownHostsFile=build/f12/test_hosts -o HostKeyAlias=192.168.0.166 root@"$host" "$@"
}
select_pair(){ python3 ota/f12/select.py "$1" "$host" </dev/null; }
check(){
 local pair=$1 slot=${1#*-} mode=${1%-*} part root info sample
 case "$pair" in linear-a) part=3;;linear-b) part=10;;hdr2-a) part=12;;hdr2-b) part=13;;*) return 2;;esac
 root=6; if [[ $slot == b ]];then root=7;fi
 date -Is
 select_pair status
 remote "set -e
 grep -Fx 'slot=$slot mode=$mode fit=p$part release=e2-f12-$slot' /data/boot/selection-last
 grep -Fx e2-f12-$slot /etc/k7-release-id
 disk=\$(readlink -f /dev/k7-system)
 test \$(readlink -f /dev/k7-boot) = \${disk}p$part
 dev=\$(cat /sys/class/block/\${disk##*/}p$root/dev)
 grep -F \" \$dev / / \" /proc/self/mountinfo
 pidof video_ui
 readlink /run/k7-active-camera-iq.json"
 sample=$(remote 'grep mainpath /proc/rkisp-vir2')
 sleep 2
 info=$(remote 'grep -E "Input|Isp |mainpath|ErrCnt" /proc/rkisp-vir2')
 echo "$sample";echo "$info"
 grep -q 'mainpath.*3840x2160' <<<"$info"
 if grep -Fq "$sample" <<<"$info"; then return 1; fi
  if [[ $mode == linear ]];then
   grep -q '3840x2160@60fps' <<<"$info"
   remote 'systemctl is-active --quiet rk3576-panel && pidof monitor_service && grep -q "format: NV12" /sys/kernel/debug/dri/0/summary'
   iq=imx415-bt709-full.json
 else
   grep -q '3840x2160@30fps' <<<"$info"
   remote 'grep "HDRMGE .*ON" /proc/rkisp-vir2'
   iq=imx415-hdr2-gamma-090.json
 fi
 actual=$(remote 'sha256sum /proc/$(pidof rkaiq_3A_server)/root/etc/iqfiles/imx415*')
 echo "$actual"
 grep -Fx "${actual%% *}  opt/rk3576/config/$iq" build/e2/release/second.sha256
 echo "PASS $pair"
}
check "$1"
shift
for goal in "$@";do
 old=$(remote 'cat /proc/sys/kernel/random/boot_id')
 select_pair "$goal"
 remote 'sync; systemctl reboot --no-block' || :
 sleep 10
 for n in {1..25};do
  id=$(remote 'cat /proc/sys/kernel/random/boot_id' 2>/dev/null || :)
  if [[ -n $id && $id != "$old" ]];then break;fi
  sleep 3
 done
 [[ -n $id && $id != "$old" ]]
 echo "boot $id"
 sleep 12
 check "$goal"
done
