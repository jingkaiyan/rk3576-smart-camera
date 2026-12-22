#!/bin/bash
# Test Avahi messages only on a private bus, never on the host system bus.
set -euo pipefail
cd "$(dirname "$0")/../.."
ip=${1:?supply a local non-loopback IPv4 address}
d=$(mktemp -d /tmp/g4-XXXXXXXX)
cleanup(){
    if [[ -n ${pid:-} ]];then kill "$pid" 2>/dev/null || :;wait "$pid" || :;fi
    rm -f "$d/bus" "$d/probe"
    rmdir "$d"
}
trap cleanup EXIT
g++ -std=c++17 -pthread -I. -Isrc/network tests/media/g4_dns_sd_private.cpp src/network/k7_mdns.cpp $(pkg-config --cflags --libs gio-2.0) -o "$d/probe"
export DBUS_SYSTEM_BUS_ADDRESS="unix:path=$d/bus"
dbus-daemon --session --nofork --address="$DBUS_SYSTEM_BUS_ADDRESS" &
pid=$!
for step in {1..100};do [[ -S $d/bus ]] && break; sleep .02;done
"$d/probe" "$ip" off
"$d/probe" "$ip" on
