#!/bin/bash
set -euo pipefail
cc=$(cat build/f12/u-boot/.cc)
d=ota/f13
o=build/f13
gcc -Wall -Wextra -Werror -O2 "$d/test.c" -o "$o/test"
"$o/test" |tee "$o/test.log"
"${cc}gcc" -Wall -Wextra -Werror -static -Os -s "$d/bootctl.c" -o "$o/k7-bootctl"
"${cc}gcc" -Wall -Werror -static -Os -s "$d/wdt-test.c" -o "$o/wdt-test"
cp "$d"/{k7-trial.*,install.sh,watchdog.conf} "$o"
(cd "$o";sha256sum k7-bootctl k7-trial.* watchdog.conf p1.img >checks)
