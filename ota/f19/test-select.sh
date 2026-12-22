#!/bin/sh
# Only copied generations are damaged. Never change running bind sources.
set -eu
umask 077
d=$(mktemp -d /run/k7-check.XXXXXX)
trap 'rm -rf "$d"' EXIT
cp -a /data/k7-resources "$d/copy"
cd "$d/copy"
read -r a b floor <state
test "$a" -gt 0 && test "$b" -gt 0
sed -e "s|^root=.*|root=$PWD|" -e "s|^live=.*|live=$d/link|" /usr/sbin/k7-resources >"$d/check"
mkdir g999999999
sh "$d/check" prepare
test "$(readlink "$d/link")" = "$PWD/g$a"
echo "committed g$a selected, orphan ignored"
echo broken >>"g$a/model.rknn"
sh "$d/check" prepare
test "$(readlink "$d/link")" = "$PWD/g$b"
printf x >>"g$b/manifest.sig"
sh "$d/check" prepare
test ! -L "$d/link"
echo selection-ok
