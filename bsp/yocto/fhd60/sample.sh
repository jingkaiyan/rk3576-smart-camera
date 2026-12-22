#!/bin/sh
set -eu
p=/run/rk3576-monitor
for i in $(seq 1 126);do
 cat "$p/encoder.progress";echo
 grep -oE '"(frame|time|inference|age|preprocess|ceiling|rate|ipcGaps|expired|ready|directDma)":[^,}]*' "$p/people.json"|tr '\n' ',';echo
 sleep 1
done
