#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
dir=$tmp/steamrtarm64
mkdir "$dir"
cc=(${CC:-cc} -O2 -Wall -Wextra -Werror)
"${cc[@]}" realloc-quarantine.c -pthread -o "$dir/steam"
ln "$dir/steam" "$dir/fossilize_replay"

shim=$PWD/../realloc-quarantine/steam-realloc-quarantine.so

# 1. Confirm the UAF reproducer actually aborts/crashes on glibc without the shim,
#    and still crashes on an unrelated binary even when the shim is preloaded.
set +e
unset LD_PRELOAD EXPECTED_PRELOAD
( ulimit -c 0; "$dir/steam" repro-crash ) 2>/dev/null
baseline_rc=$?
( ulimit -c 0; LD_PRELOAD="$shim" "$dir/fossilize_replay" repro-crash ) 2>/dev/null
unrelated_rc=$?
set -e
if [ "$baseline_rc" -eq 0 ]; then
    echo "Expected baseline UAF reproducer to fail without steam-realloc-quarantine.so" >&2
    exit 1
fi
if [ "$unrelated_rc" -eq 0 ]; then
    echo "Expected unrelated binary to stay unquarantined under steam-realloc-quarantine.so" >&2
    exit 1
fi

# 2. Sole LD_PRELOAD entry: client activates, passes UAF + threads + fork, and
#    strips LD_PRELOAD before spawning children.
unset EXPECTED_PRELOAD
LD_PRELOAD="$shim" "$dir/steam" client "$dir/fossilize_replay"

# 3. Unrelated binary: strips itself and stays inactive.
LD_PRELOAD="$shim" "$dir/fossilize_replay" unrelated

# 4. Self-stripping from first, middle, last, and space-separated positions.
for name in caller remote-play after; do
    "${cc[@]}" -shared -fPIC -x c /dev/null -o "$tmp/$name.so"
done
EXPECTED_PRELOAD="$tmp/after.so" \
    LD_PRELOAD="$shim:$tmp/after.so" "$dir/steam" client unused
EXPECTED_PRELOAD="$tmp/caller.so:$tmp/after.so" \
    LD_PRELOAD="$tmp/caller.so:$shim:$tmp/after.so" "$dir/steam" client unused
EXPECTED_PRELOAD="$tmp/caller.so:$tmp/remote-play.so" \
    LD_PRELOAD="$tmp/caller.so:$tmp/remote-play.so:$shim" "$dir/steam" client unused
EXPECTED_PRELOAD="$tmp/caller.so $tmp/after.so" \
    LD_PRELOAD="$tmp/caller.so $shim $tmp/after.so" "$dir/steam" client unused

# 5. Interop with steam-shader-cache.so when steam-shader-cache.so is last.
shader_shim=$PWD/../shader-cache/steam-shader-cache.so
if [ -r "$shader_shim" ]; then
    EXPECTED_PRELOAD="$tmp/caller.so:$tmp/remote-play.so" \
        LD_PRELOAD="$tmp/caller.so:$tmp/remote-play.so:$shim:$shader_shim" \
        "$dir/steam" client "$dir/fossilize_replay"
fi
