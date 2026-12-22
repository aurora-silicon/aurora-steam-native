#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/steamrtarm64"
client=$tmp/steamrtarm64/streaming_client
${CC:-cc} -Wall -Wextra -Werror -shared -fPIC remote-play-probe.c -o "$tmp/probe.so"
${CC:-cc} -Wall -Wextra -Werror remote-play.c -o "$client" $(pkg-config --cflags --libs gbm)
preload="$PWD/../remote-play/remote-play.so:$tmp/probe.so"
ln "$client" "$tmp/other"
LD_PRELOAD="$preload" "$tmp/other" unrelated
LD_PRELOAD="$preload" "$client" stateful
LIBVA_DRIVER_NAME=invalid-driver LD_PRELOAD="$preload" "$client" unavailable
if [[ ${1:-} == --va ]]; then
    ffmpeg -v error -f lavfi -i color=red:size=320x240:rate=30 -frames:v 35 -c:v libx264 \
        -threads 1 -preset ultrafast -tune zerolatency -x264-params aud=1 -f h264 "$tmp/video.264"
    # Simulate Steam carrying a conflicting FFmpeg with the same soname.
    touch "$tmp/libavcodec.so.$(pkg-config --modversion libavcodec | cut -d. -f1)"
    LD_LIBRARY_PATH="$tmp" LD_PRELOAD="$preload" "$client" slices "$tmp/video.264"
fi
