#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Ryan Murray <ryan@aurorasilicon.org>
#
# Run Valve's native ARM64 Linux Steam client in a 4 KiB userspace page tree
# and honour the client's exit-status-42 restart request after self-updates.
set -euo pipefail
: "${AURORA_STEAM_ROOT:?native Valve Steam root required}"
# userpages is built from tools/aurora-userpages in the aurora-silicon/linux tree.
# Exported: Proton compatibility tools started by Steam run their native Wine under
# the same launcher and read this variable from the environment.
export AURORA_USERPAGES_LAUNCHER=${AURORA_USERPAGES_LAUNCHER:-$(command -v userpages || echo /usr/libexec/aurora/userpages)}
[ -x "$AURORA_USERPAGES_LAUNCHER" ] || { echo "userpages launcher not found: $AURORA_USERPAGES_LAUNCHER" >&2; exit 2; }
[ -x "$AURORA_STEAM_ROOT/steamrtarm64/steam" ]
export AURORA_STEAM_ROOT
# Older installations left Valve's shader helpers at 0666. Avoid starting
# Python on the common path and never follow links or chmod by pathname.
aurora_runtime="$AURORA_STEAM_ROOT/steamrtarm64"
aurora_repair=()
for aurora_helper in fossilize_replay vulkandriverquery gldriverquery; do
 aurora_path="$aurora_runtime/$aurora_helper"
 if [[ ! -L "$aurora_path" && -f "$aurora_path" && ! -x "$aurora_path" ]]; then
  aurora_repair+=("$aurora_helper")
 fi
done
if (( ${#aurora_repair[@]} )) && [[ ! -L "$AURORA_STEAM_ROOT" && ! -L "$aurora_runtime" ]]; then
 python3 -I - "$AURORA_STEAM_ROOT" "${aurora_repair[@]}" <<'PYTHON' || true
import os, stat, struct, sys

try:
    flags = os.O_DIRECTORY | os.O_NOFOLLOW | os.O_PATH
    root = os.open(sys.argv[1], flags)
    runtime = os.open("steamrtarm64", flags, dir_fd=root)
except OSError:
    sys.exit(0)
for name in sys.argv[2:]:
    try:
        fd = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=runtime)
        with os.fdopen(fd, "rb", buffering=0) as stream:
            info = os.fstat(fd)
            if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or info.st_mode & 0o111:
                continue
            # Little-endian ELF64, ET_EXEC or ET_DYN, EM_AARCH64.
            header = stream.read(64)
            if len(header) != 64 or not header.startswith(b"\x7fELF\x02\x01"):
                continue
            kind, machine = struct.unpack_from("<HH", header, 16)
            if kind in (2, 3) and machine == 183:
                os.fchmod(fd, 0o755)
    except OSError:
        # A read-only or concurrently updated client can still launch.
        continue
PYTHON
fi
# Valve's steam.sh raises the soft open-file limit to the hard limit before it
# starts the client; the native entry point skips that script. Under a systemd
# user unit the soft limit is 1024, and current clients exhaust it while starting
# ("socket(): Too many open files"), then crash.
ulimit -Sn "$(ulimit -Hn)" 2>/dev/null || true
# FEX titles render through the guest graphics provider. The stock guest rootfs
# carries a Mesa without Apple G17P support (every GPU job fails with EINVAL);
# prefer the Aurora provider, built from the same Mesa source as the host
# driver, when it is installed and the caller did not choose one.
AURORA_FEX_GRAPHICS_PROVIDER=${AURORA_FEX_GRAPHICS_PROVIDER:-/usr/share/guestos/aurora-fex-mesa/graphics_provider.json}
if [ -z "${STEAM_COMPAT_GRAPHICS_PROVIDER:-}" ] &&
   [ -z "${PRESSURE_VESSEL_GRAPHICS_PROVIDER:-}" ] &&
   [ -r "$AURORA_FEX_GRAPHICS_PROVIDER" ]; then
 export STEAM_COMPAT_GRAPHICS_PROVIDER=$AURORA_FEX_GRAPHICS_PROVIDER
fi
# Leave PROTON_ENABLE_WAYLAND unset by default so Proton presents through
# X11/XWayland until Wine's Wayland driver matches X11 frame pacing on GNOME
# (aurora-steam-native#101). Callers or per-game launch options opt in with
# PROTON_ENABLE_WAYLAND=1.
# Steam's FEX compatibility tool template enables ProfileStats=1 for MangoHud
# FEX counters, allocating per-thread SHM stats and instrumenting every FEX
# game by default. Keep it off unless the caller opts in with FEX_PROFILESTATS=1,
# matching proton/aurora-proton.
export FEX_PROFILESTATS=${FEX_PROFILESTATS-0}
# Disable FEX runtime telemetry and SLR4 per-launch locale regeneration by
# default (keeps SteamLinuxRuntime_4 startup under 1s), and skip NVAPI/Xalia
# Proton helpers that have no benefit on Apple Silicon. Callers override any
# of these by exporting them beforehand.
export FEX_DISABLETELEMETRY=${FEX_DISABLETELEMETRY-1}
export PRESSURE_VESSEL_GENERATE_LOCALES=${PRESSURE_VESSEL_GENERATE_LOCALES-0}
export PROTON_USE_XALIA=${PROTON_USE_XALIA-0}
export PROTON_ENABLE_NVAPI=${PROTON_ENABLE_NVAPI-0}
# Apple Silicon uses unified coherent memory (UMA): keep vkd3d-proton host
# allocations cached unless the caller opted out (VKD3D_CONFIG="" or
# AURORA_VKD3D_FORCE_HOST_CACHED=0 or no_force_host_cached).
if [ "${AURORA_VKD3D_FORCE_HOST_CACHED:-1}" != 0 ]; then
 if [[ ! ${VKD3D_CONFIG+x} ]]; then
  export VKD3D_CONFIG=force_host_cached
 elif [ -n "$VKD3D_CONFIG" ]; then
  case ",$VKD3D_CONFIG," in
   *,force_host_cached,*|*,no_force_host_cached,*) ;;
   *) export VKD3D_CONFIG="$VKD3D_CONFIG,force_host_cached" ;;
  esac
 fi
fi
# Steam runs Windows games in its own Proton Experimental until told otherwise,
# and the tool Valve names for a title outranks the default in Settings. Neither
# has the FEX, Wine and Direct3D builds in Aurora Proton, so make that the
# default when it is present. The client reads "<app ID> <priority> <tool>" here;
# app ID 0 is the default for every game that needs a compatibility tool.
# Valve's titles use 100 or less unless its data says otherwise, and a choice in a
# game's properties is 250. From 250 a default would also move native Linux games
# to Proton, so stay between.
# A different default already chosen in Settings is left in charge.
if [[ ! ${STEAM_COMPAT_TOOL_MAPPINGS+x} ]] &&
   [[ -n "${STEAM_EXTRA_COMPAT_TOOLS_PATHS:-}" || -d "$AURORA_STEAM_ROOT/compatibilitytools.d" ||
      -d /usr/share/steam/compatibilitytools.d || -d /usr/local/share/steam/compatibilitytools.d ]]; then
 aurora_tool=$(python3 -I - "$AURORA_STEAM_ROOT" "${STEAM_EXTRA_COMPAT_TOOLS_PATHS:-}" <<'PYTHON'
import re, sys
from pathlib import Path

TOKEN = re.compile(r'"((?:\\.|[^"\\])*)"|([{}])|//[^\n]*')


def load(path):
    top = node = {}
    parents, key = [], None
    for match in TOKEN.finditer(path.read_text(encoding="utf-8", errors="replace")):
        word, brace = match.groups()
        if brace == "{":
            parents.append(node)
            child = node[key] = {}
            node, key = child, None
        elif brace:
            node, key = parents.pop(), None
        elif word is not None and key is None:
            key = word
        elif word is not None:
            node[key], key = word, None
    if parents:
        raise ValueError(f"unfinished file: {path}")
    return top


def get(node, *names):
    for name in names:
        if not isinstance(node, dict):
            return None
        node = next((value for key, value in node.items() if str(key).lower() == name), None)
    return node


def aurora_tools(directory):
    try:
        tools = get(load(directory / "compatibilitytool.vdf"), "compatibilitytools", "compat_tools")
    except (OSError, ValueError, IndexError):
        return []
    if not isinstance(tools, dict) or not (directory / "proton").is_file():
        return []
    return [name for name in tools if re.fullmatch(r"Aurora-Proton[\w.+-]*", str(name))]


def version(name):
    return [int(part) for part in re.findall(r"\d+", name)]


root = Path(sys.argv[1])
try:
    chosen = get(load(root / "config/config.vdf"), "installconfigstore", "software", "valve", "steam",
                 "compattoolmapping", "0", "name")
except FileNotFoundError:
    chosen = None
except (OSError, ValueError, IndexError):
    # A file that cannot be read may still hold a choice.
    sys.exit(0)
if chosen and not str(chosen).startswith("Aurora-Proton"):
    sys.exit(0)
# The packaged tool first, then the directories Steam itself searches.
paths = [Path(path) for path in sys.argv[2].split(":") if path]
paths += [root / "compatibilitytools.d", Path("/usr/share/steam/compatibilitytools.d"),
          Path("/usr/local/share/steam/compatibilitytools.d")]
for path in paths:
    try:
        directories = [path, *path.iterdir()]
    except OSError:
        continue
    names = [name for directory in directories for name in aurora_tools(directory)]
    if names:
        print(max(names, key=version))
        break
PYTHON
 ) || aurora_tool=
 if [ -n "$aurora_tool" ]; then
  export STEAM_COMPAT_TOOL_MAPPINGS="0 200 $aurora_tool"
 fi
fi
# steamclient.so, steamui.so and the other client modules link a private libpng
# 1.6.37 and export its symbols. Steam's bundled SDL3_image loads the host's
# libpng16.so.16 for the client's PNG images, and calls inside that library then
# resolve partly to the client's exported copy. The two disagree on png_struct's
# layout, so the client dies with SIGSEGV in png_create_info_struct before its
# first window. Preloading the host libpng puts one copy first in the global
# scope for every caller. AURORA_STEAM_LIBPNG names a different library, and an
# empty value turns the preload off. The preload goes on the client's command
# alone (below): the userpages launcher and the checks before each start run
# without it.
if [[ ! ${AURORA_STEAM_LIBPNG+x} ]]; then
 AURORA_STEAM_LIBPNG=
 for candidate in /usr/lib64/libpng16.so.16 /usr/lib/aarch64-linux-gnu/libpng16.so.16 /usr/lib/libpng16.so.16; do
  if [ -r "$candidate" ]; then AURORA_STEAM_LIBPNG=$candidate; break; fi
 done
fi
if [ -n "$AURORA_STEAM_LIBPNG" ] && [ -r "$AURORA_STEAM_LIBPNG" ]; then
 export AURORA_STEAM_CLIENT_PRELOAD="$AURORA_STEAM_LIBPNG${LD_PRELOAD:+:$LD_PRELOAD}"
else
 unset AURORA_STEAM_CLIENT_PRELOAD
fi
# The native streaming_client inherits the client preload. The small shim
# opens its VA backend only on a stateless H.264 probe in that executable.
aurora_libexec=$(dirname -- "$(readlink -f -- "${BASH_SOURCE[0]}")")
if [[ "$aurora_libexec" != *[[:space:]:]* ]] && [ -x "$AURORA_STEAM_ROOT/steamrtarm64/streaming_client" ] &&
   [ -r "$aurora_libexec/remote-play.so" ] && [ -r "$aurora_libexec/remote-play-va.so" ]; then
 aurora_preload=${AURORA_STEAM_CLIENT_PRELOAD:-${LD_PRELOAD:-}}
 export AURORA_STEAM_CLIENT_PRELOAD="${aurora_preload:+$aurora_preload:}$aurora_libexec/remote-play.so"
fi
# Keep the cache adapter last. It removes its own entry before the client
# starts any child processes, leaving the existing preloads in order.
if [[ "$aurora_libexec" != *[[:space:]:]* ]] && [ -f "$AURORA_STEAM_ROOT/steamrtarm64/fossilize_replay" ] &&
   [ -r "$aurora_libexec/steam-shader-cache.so" ]; then
 aurora_preload=${AURORA_STEAM_CLIENT_PRELOAD:-${LD_PRELOAD:-}}
 export AURORA_STEAM_CLIENT_PRELOAD="${aurora_preload:+$aurora_preload:}$aurora_libexec/steam-shader-cache.so"
fi
# Valve's native ARM64 client builds its tray menu with GTK 2 and dlopens
# libappindicator.so.1. Append the compatibility shim directory to Steam's
# LD_LIBRARY_PATH (after SYSTEM_LD_LIBRARY_PATH is saved) only when the host
# does not already provide a native libappindicator.so.1, so distributions
# with GTK 2 libappindicator (such as Fedora) keep using their native library.
unset AURORA_STEAM_APPINDICATOR_DIR
if [[ "$aurora_libexec" != *:* ]] && [ -r "$aurora_libexec/appindicator/libappindicator.so.1" ]; then
 aurora_host_appindicator=${AURORA_STEAM_HOST_APPINDICATOR-}
 if [[ ! ${AURORA_STEAM_HOST_APPINDICATOR+x} ]]; then
  aurora_host_appindicator=
  for candidate in /usr/lib64/libappindicator.so.1 \
                   /usr/lib/aarch64-linux-gnu/libappindicator.so.1 \
                   /usr/lib/libappindicator.so.1 \
                   /run/current-system/sw/lib/libappindicator.so.1; do
   if [ -r "$candidate" ]; then aurora_host_appindicator=$candidate; break; fi
  done
  if [ -z "$aurora_host_appindicator" ]; then
   aurora_ldconfig=$(command -v ldconfig 2>/dev/null || { [ -x /sbin/ldconfig ] && echo /sbin/ldconfig; } || true)
   if [ -n "$aurora_ldconfig" ]; then
    aurora_shim_real=$(readlink -f -- "$aurora_libexec/appindicator/libappindicator.so.1" 2>/dev/null || true)
    aurora_ld_hit=$("$aurora_ldconfig" -p 2>/dev/null |
     awk '!found && $1 == "libappindicator.so.1" && $0 ~ /\([^)]*AArch64[^)]*\)[[:space:]]*=>[[:space:]]*/ {
      sub(/^.*=>[[:space:]]*/, ""); print; found = 1
     }' || true)
    if [ -n "$aurora_ld_hit" ] && [ -r "$aurora_ld_hit" ] &&
       [ "$(readlink -f -- "$aurora_ld_hit" 2>/dev/null || true)" != "$aurora_shim_real" ]; then
     aurora_host_appindicator=$aurora_ld_hit
    fi
   fi
  fi
 fi
 if [ -z "$aurora_host_appindicator" ] || [ ! -r "$aurora_host_appindicator" ]; then
  export AURORA_STEAM_APPINDICATOR_DIR="$aurora_libexec/appindicator"
 fi
fi
# The session can retain an older deprecated ICD override after the Steam
# wrapper selects a newer prefix. Keep one source of Vulkan driver selection
# for Steam and every runtime child; older loaders use their default catalog.
if [[ ${VK_DRIVER_FILES+x} ]]; then
 unset VK_ICD_FILENAMES
fi
# Steam and its runtime children outlive the process that starts this loop.
# A hardware runner or terminal may close its capture pipes after startup;
# pressure-vessel resets SIGPIPE and would die on its next diagnostic write.
# Keep both inherited streams on an owned regular file across every restart.
AURORA_STEAM_CONSOLE_LOG=${AURORA_STEAM_CONSOLE_LOG:-${XDG_STATE_HOME:-$HOME/.local/state}/aurora-steam-native4k/console.log}
# Only the log is private. Steam and its games get the caller's umask back:
# under 077, no other user could read a shared library they install into.
aurora_umask=$(umask)
umask 077
mkdir -p -- "$(dirname -- "$AURORA_STEAM_CONSOLE_LOG")" || :
# Every start appends to the log. Past 8 MiB, keep its end in console.log.1 and
# empty it in place: a client that is already running (this start may only hand
# it a steam:// link) still appends to this file, so it must not be renamed.
# If the disk is too full for the copy, emptying the log matters more.
aurora_log_limit=$((8 * 1024 * 1024))
if [ -f "$AURORA_STEAM_CONSOLE_LOG" ] &&
   [ "$(stat -Lc %s -- "$AURORA_STEAM_CONSOLE_LOG")" -gt "$aurora_log_limit" ]; then
 { rm -f -- "$AURORA_STEAM_CONSOLE_LOG.1" &&
   tail -c "$aurora_log_limit" -- "$AURORA_STEAM_CONSOLE_LOG" > "$AURORA_STEAM_CONSOLE_LOG.1"; } ||
  rm -f -- "$AURORA_STEAM_CONSOLE_LOG.1" || true
 : > "$AURORA_STEAM_CONSOLE_LOG" || :
fi
[ -e "$AURORA_STEAM_CONSOLE_LOG" ] || : > "$AURORA_STEAM_CONSOLE_LOG" || :
umask "$aurora_umask"
# Steam is where a full disk gets its games removed, so it has to start on one.
# Do without the log then, and let no message below end the launch.
if ! echo "Compatibility tool mappings: ${STEAM_COMPAT_TOOL_MAPPINGS:-none, Steam chooses}" \
      2>/dev/null >> "$AURORA_STEAM_CONSOLE_LOG"; then
 echo "Warning: cannot write $AURORA_STEAM_CONSOLE_LOG, starting Steam without a log" >&2 || :
 AURORA_STEAM_CONSOLE_LOG=/dev/null
fi
exec >> "$AURORA_STEAM_CONSOLE_LOG" 2>&1
# Steam sets nothing per game, and the client starts Proton itself. GE-Proton and
# Aurora Proton run ~/.config/protonfixes/localfixes/<app ID>.py before that game,
# so put the CPU limit there for Cyberpunk 2077 (1091500). It has to be a copy:
# Proton runs in a container without this directory. A file without our line is
# the user's own fix and stays.
aurora_topology="$aurora_libexec/aurora-cpu-topology"
aurora_fix="$HOME/.config/protonfixes/localfixes/1091500.py"
if [ ! -r "$aurora_topology" ]; then
 echo "Warning: $aurora_topology is missing, Cyberpunk 2077 will see every CPU" || :
elif [ -L "$aurora_fix" ] ||
     { [ -e "$aurora_fix" ] && ! grep -qs "^# Managed by aurora-steam-native" -- "$aurora_fix"; }; then
 echo "Keeping your own $aurora_fix" || :
elif ! cmp -s -- "$aurora_topology" "$aurora_fix"; then
 { mkdir -p -- "${aurora_fix%/*}" && cp -- "$aurora_topology" "$aurora_fix.$$" &&
   mv -f -- "$aurora_fix.$$" "$aurora_fix"; } ||
  { rm -f -- "$aurora_fix.$$" || :; echo "Warning: cannot write $aurora_fix" || :; }
fi
# Vendor steam.sh documents exit42 as an explicit request to restart.
# Keep the parent and every requested restart inside this inherited4K tree.
exec "$AURORA_USERPAGES_LAUNCHER" 4k /bin/bash -c '
 set -euo pipefail
 [ "$(getconf PAGE_SIZE)" = 4096 ] || { echo "4K process contract not active" >&2; exit 2; }
 cd "$AURORA_STEAM_ROOT"
 # The client starts host programs (xdg-open, lspci) with SYSTEM_LD_LIBRARY_PATH and SYSTEM_PATH, and falls back
 # to its own library path without them. Its older libnghttp2 then breaks every program that uses the libcurl
 # of the host. Save both before the client directories go in front, as the vendor steam.sh does.
 export SYSTEM_LD_LIBRARY_PATH="${LD_LIBRARY_PATH-}" SYSTEM_PATH="$PATH"
 export LD_LIBRARY_PATH="$AURORA_STEAM_ROOT/steamrtarm64:$AURORA_STEAM_ROOT/steamrtarm64/libs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}${AURORA_STEAM_APPINDICATOR_DIR:+:$AURORA_STEAM_APPINDICATOR_DIR}"
 unset STEAM_RUNTIME STEAM_RUNTIME_LIBRARY_PATH AURORA_STEAM_APPINDICATOR_DIR
 AURORA_CLIENT_PRELOAD_SET=${AURORA_STEAM_CLIENT_PRELOAD+x}
 AURORA_CLIENT_PRELOAD=${AURORA_STEAM_CLIENT_PRELOAD-}
 unset AURORA_STEAM_CLIENT_PRELOAD
 aurora_client() {
  if [ -n "$AURORA_CLIENT_PRELOAD_SET" ]; then
   LD_PRELOAD=$AURORA_CLIENT_PRELOAD "$AURORA_NATIVE_BINARY" "$@"
  else
   "$AURORA_NATIVE_BINARY" "$@"
  fi
 }
 AURORA_RESTARTS=0
 AURORA_RESTART_LIMIT=${AURORA_STEAM_RESTART_LIMIT:-8}
 [[ "$AURORA_RESTART_LIMIT" =~ ^[0-9]+$ ]] || { echo "Invalid restart limit" >&2; exit 2; }
 AURORA_BETA=${AURORA_STEAM_BETA:-}
 if [ -n "$AURORA_BETA" ]; then
  [[ "$AURORA_BETA" =~ ^[A-Za-z0-9._-]+$ ]] || { echo "Invalid AURORA_STEAM_BETA: $AURORA_BETA" >&2; exit 2; }
 fi
 while :; do
  [ "$(getconf PAGE_SIZE)" = 4096 ] || { echo "4K contract lost" >&2; exit 2; }
  AURORA_NATIVE_BINARY="$AURORA_STEAM_ROOT/steamrtarm64/steam"
  [ -x "$AURORA_NATIVE_BINARY" ] || { echo "Native Steam entry missing after update" >&2; exit 2; }
  python3 -c "import pathlib,struct,sys; d=pathlib.Path(sys.argv[1]).open(\"rb\").read(20); assert d[:4]==b\"\\x7fELF\" and d[4:6]==bytes([2,1]) and struct.unpack_from(\"<H\",d,18)[0]==183, \"Steam entry is not ELF64 little-endian AArch64\"" "$AURORA_NATIVE_BINARY"
  # The vendor steam.sh links ~/.steam/bin32 and bin64 to the runtime directories before every start, and
  # Steam builds the LD_PRELOAD of each game of gameoverlayrenderer.so from them (bin64/../steamrtarm64 for arm64).
  # The native entry does not make the links and an update removes them, so redo them before each start.
  # The same goes for sdk32 and sdk64, where libsteam_api.so in native x86 games (run by FEX) loads
  # steamclient.so. They must follow this client: another build of the library does not match its IPC calls.
  for aurora_link in bin32:ubuntu12_32 bin64:ubuntu12_64 sdk32:linux32 sdk64:linux64; do
   aurora_target="$AURORA_STEAM_ROOT/${aurora_link#*:}"
   [ -d "$aurora_target" ] || continue
   aurora_alias="$HOME/.steam/${aurora_link%%:*}"
   if [ -L "$aurora_alias" ]; then
    ln -sfT -- "$aurora_target" "$aurora_alias" || :
   elif [ -e "$aurora_alias" ]; then
    printf "Warning: %s is not a symlink, leaving it unchanged\n" "$aurora_alias" >&2 || :
   else
    # An explicit AURORA_STEAM_ROOT can bypass the installer.
    mkdir -p -- "$HOME/.steam" || :
    ln -sT -- "$aurora_target" "$aurora_alias" || :
   fi
  done
  if [ ! -r "$HOME/.steam/sdk64/steamclient.so" ]; then
   printf "Warning: %s/.steam/sdk64/steamclient.so does not resolve; x86_64/FEX games need linux64/steamclient.so\n" "$HOME" >&2 || :
  fi
  # Steam registers its Vulkan overlay layer for i386 and x86_64 only. Register the arm64 build for native
  # arm64 games (Proton aarch64, FEX ARM64EC): enable_environment keeps it out of everything Steam did not start.
  aurora_overlay="$AURORA_STEAM_ROOT/steamrtarm64/steamoverlayvulkanlayer.so"
  aurora_layers="${XDG_DATA_HOME:-$HOME/.local/share}/vulkan/implicit_layer.d"
  if [ -r "$aurora_overlay" ] && [ ! -e "$aurora_layers/steamoverlay_arm64.json" ]; then
   if ! { mkdir -p -- "$aurora_layers" &&
          cat > "$aurora_layers/aurora-steamoverlay_arm64.json.tmp" <<AURORA_LAYER_EOF &&
{
	"file_format_version" : "1.0.0",
	"layer" : {
		"name": "VK_LAYER_VALVE_steam_overlay_arm64",
		"type": "GLOBAL",
		"library_path": "$aurora_overlay",
		"api_version": "1.3.207",
		"implementation_version": "1",
		"description": "Steam Overlay Layer",
		"disable_environment": { "DISABLE_VK_LAYER_VALVE_steam_overlay_1": "1" },
		"enable_environment": { "ENABLE_VK_LAYER_VALVE_steam_overlay_1": "1" }
	}
}
AURORA_LAYER_EOF
          mv -f -- "$aurora_layers/aurora-steamoverlay_arm64.json.tmp" "$aurora_layers/aurora-steamoverlay_arm64.json"; }; then
    echo "Warning: cannot register the ARM64 Steam overlay layer" >&2 || :
   fi
  fi
  # The native capture library has private entry point names. Defer to
  # Steam if it registers the ARM64 layer itself after a client update.
  aurora_capture="$AURORA_STEAM_ROOT/steamrtarm64/libVkLayer_steam_fossilize.so"
  aurora_manifest="$aurora_layers/aurora-steamfossilize_arm64.json"
  if [ -f "$aurora_capture" ] && [ -r "$aurora_capture" ] && [ ! -e "$aurora_layers/steamfossilize_arm64.json" ]; then
   if ! python3 -I - "$aurora_capture" "$aurora_manifest" <<\AURORA_FOSSILIZE_EOF
import json, os, sys, tempfile
from pathlib import Path

library, manifest = map(Path, sys.argv[1:])
layer = {
    "name": "VK_LAYER_VALVE_steam_fossilize_arm64",
    "type": "GLOBAL",
    "library_path": str(library),
    "api_version": "1.3.207",
    "implementation_version": "1",
    "description": "Steam Pipeline Caching Layer",
    "disable_environment": {"DISABLE_VK_LAYER_VALVE_steam_fossilize_1": "1"},
    "enable_environment": {"ENABLE_VK_LAYER_VALVE_steam_fossilize_1": "1"},
    "functions": {
        "vkGetInstanceProcAddr": "VK_LAYER_fossilize_GetInstanceProcAddr",
        "vkGetDeviceProcAddr": "VK_LAYER_fossilize_GetDeviceProcAddr",
    },
}
manifest.parent.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(dir=manifest.parent) as directory:
    tmp = Path(directory) / manifest.name
    tmp.write_text(json.dumps({"file_format_version": "1.0.0", "layer": layer}, indent=2) + "\n")
    os.replace(tmp, manifest)
AURORA_FOSSILIZE_EOF
   then
    echo "Warning: cannot register the ARM64 Steam pipeline caching layer" >&2 || :
   fi
  elif [ -f "$aurora_manifest" ]; then
   rm -f -- "$aurora_manifest" || echo "Warning: cannot remove stale $aurora_manifest" >&2 || :
  fi
  printf "Aurora native Steam parent_pid=%s pages=4096 requested_restarts=%s\n" "$$" "$AURORA_RESTARTS" >&2 || :
  sha256sum "$AURORA_NATIVE_BINARY" >&2 || :
  if [ -n "$AURORA_BETA" ]; then
   if aurora_client -beta "$AURORA_BETA" "$@"; then
    AURORA_STATUS=0
   else
    AURORA_STATUS=$?
   fi
  else
   if aurora_client "$@"; then
    AURORA_STATUS=0
   else
    AURORA_STATUS=$?
   fi
  fi
  printf "Aurora native Steam exit_status=%s requested_restarts=%s\n" "$AURORA_STATUS" "$AURORA_RESTARTS" >&2 || :
  [ "$AURORA_STATUS" -eq 42 ] || exit "$AURORA_STATUS"
  [ "$AURORA_RESTARTS" -lt "$AURORA_RESTART_LIMIT" ] || { echo "Native Steam exhausted explicit restart requests" >&2; exit 42; }
  AURORA_RESTARTS=$((AURORA_RESTARTS+1))
 done
' aurora-steam "$@"
