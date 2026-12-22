#!/bin/bash
set -eu
src=$(cd "$(dirname "$0")/../f111" && pwd)
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
cd "$d"
echo test > owner
k7-bootctl(){ echo 'active=linear-a confirmed=linear-a trial=- left=0'; }
k7-release(){ echo "$*" > report; }
export -f k7-bootctl k7-release
sed -e "s|/data/k7-fhd/ota|$d|g;s|/run/k7-app-api.lock|$d/lock|g;s|/etc/k7-version|$d/version|g" "$src/api" >api
sed "s|/data/k7-fhd/ota|$d|g;s@/etc/k7-version@$d/version@g" "$src/boot" >boot
check(){
  echo "$2" > version
  echo "$1 1.12.1 123 digest none previous" > state
  : >report
  bash boot
  test "$(cat report)" = "$4"
  printf 'POST /status HTTP/1.1\r\nTailscale-User-Login: test\r\nX-K7-Update: 1\r\n\r\n' | bash api > response
  grep -Fq "$3" response
  echo "$1 $2 -> $3 report=[$4] OK"
}
for p in downloading installing; do check "$p" 1.12.0 interrupted "";done
check rebooting 1.12.0 rollback 'report digest rollback'
check rebooting 1.12.1 confirmed 'report digest confirmed'
