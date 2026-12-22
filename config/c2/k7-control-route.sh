#!/bin/sh
# Only the observed control-plane range. Never replace an administrator route.
set -eu
net=192.200.0.0/24
for attempt in $(seq 1 20); do
    next=$(ip -4 route show default | awk '$2=="via" && $4=="dev" && $5 ~ /^(end|eth)[0-9]+$/ {print $3,$5;exit}')
    if [ -n "$next" ]; then
        set -- $next
        if [ -z "$(ip -4 route show exact "$net")" ]; then
            ip route add "$net" via "$1" dev "$2" mtu 1200
        fi
        exit 0
    fi
    sleep 1
done
echo 'No wired gateway available for control route' >&2
exit 1
