#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
python=${G4_PYTHON:-build/cloud-venv/bin/python}
"$python" tests/network/srt_route_policy.py
"$python" tests/network/g4_grant_test.py
"$python" tests/network/g4_window_test.py
"$python" tests/network/g4_stages_test.py
"$python" tests/network/g4_physical_test.py
"$python" -m pytest -q server/stream-gateway/test_recording_api.py
"$python" tests/network/test_hevc_srt_contract.py
d=$(mktemp -d)
trap 'rm -f "$d"/com/jky/camera/*.class; rmdir "$d"/com/jky/camera "$d"/com/jky "$d"/com "$d"' EXIT
src=android/app/src/main/java/com/jky/camera
javac -d "$d" "$src"/{PlaybackHealth,LiveClock,LinkReport,G4LanPrefix,G4MediaControl}.java android/tests/{PlaybackHealth,LiveClock,LinkReport,G4LanPrefix,G4MediaControl}Test.java
for t in PlaybackHealth LiveClock LinkReport G4LanPrefix G4MediaControl; do java -ea -cp "$d" com.jky.camera."${t}Test"; done
g++ -std=c++17 -Wall -Werror -I. -Isrc/network tests/media/g4_viewer_budget.cpp -o "$d/budget"
"$d/budget"
rm "$d/budget"
echo "G4 host checks passed"
