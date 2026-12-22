#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
dir=$tmp/steamrtarm64
mkdir "$dir"
cc=(${CC:-cc} -O2 -Wall -Wextra -Werror -fno-builtin-strstr)
"${cc[@]}" -DCLIENT_LIBRARY -fPIC -shared shader-cache.c -o "$dir/steamclient.so"
"${cc[@]}" shader-cache.c -L"$dir" -Wl,-rpath,'$ORIGIN' -l:steamclient.so -o "$dir/steam"
ln "$dir/steam" "$dir/fossilize_replay"
shim=$PWD/../shader-cache/steam-shader-cache.so
unset LD_PRELOAD EXPECTED_PRELOAD
"$dir/steam" baseline unused
LD_PRELOAD="$shim" "$dir/steam" client "$dir/fossilize_replay"
LD_PRELOAD="$shim" "$dir/fossilize_replay" unrelated unused
# Simulate pre-existing caller and Remote Play libraries.
for name in caller remote-play; do
    "${cc[@]}" -shared -fPIC -x c /dev/null -o "$tmp/$name.so"
done
existing="$tmp/caller.so:$tmp/remote-play.so"
EXPECTED_PRELOAD="$existing" LD_PRELOAD="$existing:$shim" "$dir/steam" client "$dir/fossilize_replay"
