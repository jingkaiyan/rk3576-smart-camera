#!/bin/bash
# Host test: use the actual fork, exec and wait code with a fixture instead of hardware.
set -euo pipefail
d=$(mktemp -d)
trap 'rm -f "$d"/{probe,gate,gate.c}; rmdir "$d"' EXIT
cp "$(dirname "$0")/gate.inc" "$d/gate.c"
cd "$d"
sed -i 's|/usr/sbin/k7-health|./probe|;s/clock_gettime(CLOCK_BOOTTIME, \&now)/fake(\&now)/' gate.c
cat >prefix <<'EOF'
#include <err.h>
#include <unistd.h>
#include <time.h>
#include <stdlib.h>
static int fake(struct timespec *now) {
    static int count;
    now->tv_sec=atoi(getenv(count++?"END":"START"));
    return 0;
}
EOF
cat prefix gate.c >combined
mv combined gate.c
rm prefix
echo 'int main(void){ business_gate();return 0; }' >>gate.c
cc -Wall -Wextra -Werror gate.c -o gate
reject(){ if "$@";then echo "accepted invalid result";exit 1;fi; }
export START=15 END=20
reject ./gate
printf '#!/bin/sh\nexit 1\n' >probe
chmod +x probe
reject ./gate
printf '#!/bin/sh\nkill -TERM $$\n' >probe
reject ./gate
printf '#!/bin/sh\nexit 0\n' >probe
./gate
START=83 reject ./gate
END=108 reject ./gate
echo "PASS missing, failure, signal, success, start and finish deadlines"
