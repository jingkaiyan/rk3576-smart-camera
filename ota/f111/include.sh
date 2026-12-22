for n in api job boot download;do put ota/f111/$n /usr/sbin/k7-app-$n 755;done
for n in k7-app.socket k7-app@.service k7-app-job.service k7-app-report.service;do put ota/f111/$n "$sys/$n" 644;done
fs "symlink $sys/multi-user.target.wants/k7-app.socket ../k7-app.socket"
e2fsck -fn "$img"
