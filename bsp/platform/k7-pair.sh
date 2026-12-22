#!/bin/sh
# Board operator provisions one local viewer. Only public fingerprints cross the console.
set -eu
umask 077
dir=${K7_PAIR_DIR:-/data/k7-lan}
mkdir -p "$dir"
cd "$dir"
case ${1:-} in
init)
 if ! test -f lan.key; then
   openssl req -x509 -nodes -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 \
     -subj /CN=k7-lan -days 730 -keyout lan.key.new -out lan.pem.new
   mv lan.pem.new lan.pem
   mv lan.key.new lan.key
 fi
 openssl x509 -in lan.pem -noout -fingerprint -sha256 |cut -d= -f2 |tr -d ':'|tr A-F a-f > board.pin.new
 test $(wc -c < board.pin.new) = 65
 mv board.pin.new board.pin
 cat board.pin
 ;;
approve)
 test "${#2}" = 64
 case $2 in *[!0-9a-f]*) exit 2;; esac
 test -s lan.pem
 printf '%s\n' "$2" > viewer.new
 mv viewer.new viewer
 ;;
revoke) rm -f account viewer ;;
*) echo 'k7-pair.sh init | approve PHONE_SHA256 | revoke' >&2;exit 2;;
esac
