#!/usr/bin/env bash
# Library attribution only. Retain raw failures, do not apply suppressions.
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${1:-build/g1/reference}
mkdir -p "$out"
export PKG_CONFIG_PATH="$PWD/build/host-gst-dev/pkgconfig:${PKG_CONFIG_PATH:-}"
g++ -g -fsanitize=address -no-pie tests/buffers/g1_gst_reference.cpp -o "$out/ref" $(pkg-config --cflags --libs gstreamer-1.0)
for cycles in 1 10 30; do
    for kind in base codec host tuned; do
        case "$kind" in
        base) opt='' ;;
        codec) opt='x265enc tune=zerolatency !' ;;
        host) opt='video/x-raw,format=I420,width=320,height=240,framerate=30/1 ! x265enc tune=zerolatency speed-preset=ultrafast bitrate=256 key-int-max=30 option-string=bframes=0 !' ;;
        tuned) opt='video/x-raw,format=I420,width=320,height=240,framerate=30/1 ! x265enc tune=zerolatency speed-preset=veryfast bitrate=256 key-int-max=30 option-string=bframes=0 !' ;;
        esac
        log="$out/$kind$cycles.log"
        rc=0
        ASAN_OPTIONS=fast_unwind_on_malloc=0:malloc_context_size=16:detect_leaks=1 LSAN_OPTIONS="" \
            "$out/ref" "$cycles" "videotestsrc num-buffers=15 ! $opt fakesink" >"$log" 2>&1 || rc=$?
        grep -q "^completed=$cycles$" "$log" || { cat "$log"; exit 2; }
        if ((rc)); then grep -q 'LeakSanitizer: detected memory leaks' "$log" || exit "$rc"; fi
        printf '%s cycles=%s exit=%s ' "$kind" "$cycles" "$rc"
        grep SUMMARY "$log" || echo "no summary"
    done
done
