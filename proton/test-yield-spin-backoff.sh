#!/bin/bash
# SPDX-License-Identifier: MIT
# Exercise the patched Unix functions with a native Linux compiler.
set -euo pipefail
here=$(dirname -- "$(readlink -f -- "$0")")
src=${1:?usage: test-yield-spin-backoff.sh PATCHED_WINE_TREE [--benchmark]}/dlls/ntdll/unix/sync.c
shift
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
awk '/^NTSTATUS yield_once\(void\)/ { copy = 1 }
     /^NTSTATUS WINAPI NtDelayExecution\(/ { delay = 1 }
     copy { print }
     delay && /^}/ { exit }' "$src" > "$tmp/yield.inc"
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -pthread -I"$tmp" \
    "$here/yield-spin-backoff-test.c" -o "$tmp/test"
"$tmp/test" "$@"
