#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

shim=$PWD/../appindicator/libappindicator.so.1
cc=(${CC:-cc} -O2 -Wall -Wextra -Werror)

# Verify ELF metadata: SONAME, libc-only DT_NEEDED, zero TEXTREL, clean exports.
if command -v readelf >/dev/null 2>&1; then
    dyn=$(readelf -d "$shim")
    grep -q 'SONAME.*\[libappindicator\.so\.1\]' <<<"$dyn"
    needed=$(awk '/\(NEEDED\)/ { print $NF }' <<<"$dyn")
    [ "$needed" = "[libc.so.6]" ] || { echo "unexpected DT_NEEDED: $needed" >&2; exit 1; }
    ! grep -q '(TEXTREL)' <<<"$dyn"
    bad_syms=$(readelf --dyn-syms -W "$shim" |
        awk '$5 == "GLOBAL" && $7 != "UND" && $8 !~ /^app_indicator_/ { print $8 }')
    [ -z "$bad_syms" ] || { echo "unexpected exported symbols: $bad_syms" >&2; exit 1; }
fi

mkdir -p "$tmp/gtk" "$tmp/primary" "$tmp/fallback" "$tmp/missing"

"${cc[@]}" -DMOCK_GTK2 -fPIC -shared -Wl,-soname,libgtk-x11-2.0.so.0 \
    appindicator.c -o "$tmp/gtk/libgtk-x11-2.0.so.0"
"${cc[@]}" -DMOCK_GDK2 -fPIC -shared -Wl,-soname,libgdk-x11-2.0.so.0 \
    appindicator.c -o "$tmp/gtk/libgdk-x11-2.0.so.0"

"${cc[@]}" -DMOCK_BACKEND -DBACKEND_TAG=1 -fPIC -shared \
    -Wl,-soname,libayatana-appindicator3.so.1 \
    appindicator.c -o "$tmp/primary/libayatana-appindicator3.so.1" -ldl

# Fallback dir: unopenable ayatana shadows any host install, so libappindicator3 is chosen.
: > "$tmp/fallback/libayatana-appindicator3.so.1"
"${cc[@]}" -DMOCK_BACKEND -DBACKEND_TAG=2 -fPIC -shared \
    -Wl,-soname,libappindicator3.so.1 \
    appindicator.c -o "$tmp/fallback/libappindicator3.so.1" -ldl

# Missing dir: unopenable stubs shadow any host installs of both backends.
: > "$tmp/missing/libayatana-appindicator3.so.1"
: > "$tmp/missing/libappindicator3.so.1"

"${cc[@]}" appindicator.c -o "$tmp/driver" -ldl -lpthread

# 1. Primary path: local GTK 2 + GDK 2 promoted to RTLD_GLOBAL before ayatana loads.
MOCK_EXPECT_GTK2=1 MOCK_LOG="$tmp/primary.log" LD_LIBRARY_PATH="$tmp/primary" \
    "$tmp/driver" primary "$shim" \
    "$tmp/gtk/libgtk-x11-2.0.so.0" "$tmp/gtk/libgdk-x11-2.0.so.0" "$tmp/primary.log"

# 2. Fallback path: libayatana-appindicator3 absent -> falls back to libappindicator3.
MOCK_EXPECT_GTK2=1 MOCK_LOG="$tmp/fallback.log" LD_LIBRARY_PATH="$tmp/fallback" \
    "$tmp/driver" fallback "$shim" \
    "$tmp/gtk/libgtk-x11-2.0.so.0" "$tmp/gtk/libgdk-x11-2.0.so.0" "$tmp/fallback.log"

# 3. No GTK 2 loaded in process: RTLD_NOLOAD does not load GTK 2; forwarding still works.
MOCK_EXPECT_GTK2=0 MOCK_LOG="$tmp/no_gtk2.log" LD_LIBRARY_PATH="$tmp/primary" \
    "$tmp/driver" no_gtk2 "$shim" "$tmp/no_gtk2.log"

# 4. Neither backend installed: returns NULL / no-ops cleanly with zero crash.
LD_LIBRARY_PATH="$tmp/missing" "$tmp/driver" missing "$shim"
