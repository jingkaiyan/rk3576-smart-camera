#!/bin/bash
# Run from the Ubuntu project. Upload application sources only.
set -euo pipefail
project=$(cd "$(dirname "$0")/../.." && pwd)
server=jky@10.16.48.202
destination=/home/yf_disk/jky/rk3576-yocto/gateway
archive="$project/build/yocto-layout/lab-gateway-source.tgz"
cd "$project"
mkdir -p build/yocto-layout
tar --transform='s,^server/,support/,' -czf "$archive"  server/stream-gateway/{watch_server.py,lab_services.py,srs_transport.py,srs_worker.py,srt_io.py,srt_reverse.py,recording_api.py}
scp "$archive" "$server:/home/yf_disk/jky/rk3576-yocto/inputs/lab-gateway-source.tgz"
ssh "$server" "cd '$destination' && tar -xzf ../inputs/lab-gateway-source.tgz"
