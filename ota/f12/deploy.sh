#!/bin/bash
# Run at project root with the spare card booted to linear-b.
set -euo pipefail
d=ota/f12
tar -cf - -C "$d" local-profile.sh deploy-local.sh -C "$PWD/config/isp" k7-iq-select k7-camera-boot-diagnostics |
ssh -o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=yes -o UserKnownHostsFile=build/f12/test_hosts -o HostKeyAlias=192.168.0.166 "root@${HOST:-kickpi-k7.local}" 'set -e; mkdir -p /run/f12-tools; cd /run/f12-tools; tar -xf -; sh deploy-local.sh'
