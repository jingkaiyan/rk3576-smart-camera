#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"/../..
g=ota/g6
o=build/g6
l=bsp/meta-rk3576-product
mkdir -p "$o/old"
tar xzf build/g5/final-kit/inputs/camera.tar.gz -C "$o/old"
inc=$l/recipes-core/k7-ota/files
cc -I "$inc" -x c -o "$o/torn" - <ota/f13/test.c
"$o/torn"
# A fresh process boots on every power cycle, reset its static memoization.
sed -n '/^static char \*k7_fit_name/,$p' "$l/recipes-bsp/uboot/files/selector.inc" |
 sed 's/static char \*chosen;/char *chosen=NULL;/' >"$o/selector-body.h"
cc -I "$inc" -I "$o" "$g/selector.c" -o "$o/selector"
"$o/selector"
reader(){
 g++ -std=c++17 -ffunction-sections -fdata-sections -Wl,--gc-sections -I"$1" "${@:3}" "$g/reader.cpp" "$1/task_store.cpp" -lsqlite3 -pthread -o "$o/$2"
}
reader "$o/old" legacy
reader src/recording current -Isrc/control -Isrc/media
python3 "$g/stores.py"
g++ -std=c++17 -Isrc/recording -Isrc/control -Isrc/media -I. "$g/crash.cpp" -lsqlite3 -o "$o/crash"
db=$(mktemp "$o/interrupt.XXXXXX")
trap 'rm -f "$db"' EXIT
"$o/crash" "$db"
bash "$g/transaction.sh"
bash "$g/sign-test.sh"
