# aurora-steam-native

Run Valve's native ARM64 Linux Steam client on Aurora Silicon machines (MacBook
Neo, J700) without a virtual machine.

The client's ARM64 binaries assume 4 KiB pages. The Aurora kernel runs with a
16 KiB base page size, so this project starts Steam through `userpages 4k`,
which asks the kernel to give Steam and all of its descendants (Steam Runtime,
Proton, FEX, games) a 4 KiB userspace page size.

## Requirements

- An Aurora kernel built with `CONFIG_ARM64_USER4K_EXPERIMENTAL=y`
  (aurora-silicon/linux `aurora-edge` and `aurora-wip`).
- `userpages`, built from `tools/aurora-userpages` in the same kernel tree and
  installed as `/usr/libexec/aurora/userpages` or `/usr/bin/userpages`
  (where the `aurora-userpages` package puts it).
- `python3` and `gtk2` (Steam's UI modules link against GTK 2).
- A working Vulkan driver for the GPU. The wrapper keeps Steam's embedded
  browser on Zink (`MESA_LOADER_DRIVER_OVERRIDE=zink`, `GALLIUM_DRIVER=zink`,
  `LIBGL_KOPPER_DISABLE=true`); each can be overridden from the environment.

## Vulkan shader pre-caching

Valve ships native ARM64 driver queries, a Fossilize replay worker and a
pipeline capture layer. Steam looks for particular renderer names under
`mesa_shader_cache_sf` and can skip Borealis directories such as `HK_G17P_`.
Build the client compatibility library with a native C compiler before
installing or refreshing the launcher.

    make -C shader-cache check
    make -C shader-cache install libexecdir="$PWD/libexec"

Distribution packages should build for aarch64 and run
`make -C shader-cache install DESTDIR=… libexecdir=…` with the directory
containing `steam-native4k-launch-loop.sh`. The library is independent of
Remote Play. Installations without it keep the original client lookup.

The library extends the `Turnip` directory test in `steamclient.so` inside
`steamrtarm64/steam`. It leaves the renderer name, Vulkan IDs and cache
paths intact and removes itself from `LD_PRELOAD` before Steam starts
children. Remove `steam-shader-cache.so` beside the launch loop and restart
Steam to restore the original lookup.

The launcher registers the ARM64 capture layer when the library exists
and Steam has not supplied its own manifest. Steam controls activation
through `ENABLE_VK_LAYER_VALVE_steam_fossilize_1`. The optional
[`aurora-fex-vk` wrapper](docs/fex-vulkan-thunks.md) still disables capture
for thunked x86 games by default. Native ARM64 Proton inherits the switch.

To check an existing client after enabling shader pre-caching and background
processing in Steam Downloads, run the following during a game update or
launch. Fresh installations restore executable modes on the native helpers.

    root=${AURORA_STEAM_ROOT:-$HOME/.steam/root}
    stat -c '%a %n' "$root"/steamrtarm64/{vulkandriverquery,gldriverquery,fossilize_replay}
    grep -Ei 'Detected 64-bit Mesa Vulkan driver|VulkanPipelines|fossilize_replay|FOZ|bucket' \
        "$root/logs/shader_log.txt" | tail -60

Look for the active 64-bit Mesa Vulkan driver, a game bucket, replay
completion and cache reuse on the next launch. A directory on disk alone
does not establish any of those. Steam controls which games and compatibility
tools receive pipeline downloads.

## Download scheduler realloc quarantine (glibc 2.41+)

Valve's 64-bit native Steam client has a use-after-free in
`steamclient.so`'s `BStartUpdateDepotsJob()` when starting a game install
before a required dependency app (such as `SteamLinuxRuntime_4-arm64`, AppID
`4185400`) is installed: growing the download scheduler's `CUtlLinkedList` via
`realloc()` frees the old buffer while the caller still writes to offset `+8`
of the stale entry, corrupting glibc 2.41+ smallbin/tcache metadata and
triggering `free(): chunks in smallbin corrupted` or a self-deadlock inside
`crashhandler.so` (ValveSoftware/steam-for-linux#13937,
aurora-silicon/aurora-steam-native#94).

Build and install the client-only quarantine shim before installing or
refreshing the launcher:

    make -C realloc-quarantine check
    make -C realloc-quarantine install libexecdir="$PWD/libexec"

Distribution packages should build for aarch64 and run
`make -C realloc-quarantine install DESTDIR=… libexecdir=…` with the directory
containing `steam-native4k-launch-loop.sh`.

The library links only against libc (`-ldl -pthread`), activates strictly
inside `steamrtarm64/steam`, keeps small buffers (`<= 2 KiB`) moved or freed
by `realloc()` in a bounded 4096-slot FIFO ring before returning them to
glibc, strips itself from `LD_PRELOAD` before Steam starts child processes,
and disables itself in forked children. Remove `steam-realloc-quarantine.so`
beside the launch loop and restart Steam to restore stock `realloc()`.

## Tray icon

Steam opens `libappindicator.so.1` for its tray icon and gives it a GTK 2 menu.
On a host without that library, the launcher links the copy that Valve ships
inside the client, in `steamrtarm64/pv-runtime`, and the three libraries it
needs into `~/.local/state/aurora-steam-native4k/tray`. That directory goes last
in the client's library path, and the links are made again before each start.
The host still needs GTK 2.

## Remote Play on stateless video decoders

The native ARM64 streaming client looks for a stateful V4L2 decoder. Apple AVD
accepts parsed H.264 slices (`S264`). The optional [Remote Play adapter](remote-play/)
uses the host FFmpeg H.264 decoder and VA-API driver to supply the missing parsing
and reference management. The host needs H.264 High Profile VA-API decode and a
working request driver. No guest libraries or Steam client files change.

Build with a native C compiler, pkg-config and the development files for
libavcodec, libavutil and libva. For a source install, run these before installing
the launcher.

    make -C remote-play
    make -C remote-play install libexecdir="$PWD/libexec"

Distributions should build for aarch64 and install both shared libraries beside
`steam-native4k-launch-loop.sh` with `make -C remote-play install DESTDIR=… libexecdir=…`.
Check that the distribution enables FFmpeg's native H.264 decoder with VA-API.
An OpenH264-only build cannot use this path.

The launcher preloads a small shim when both libraries and the streaming client
are present. Only `steamrtarm64/streaming_client` gets an in-process decoder,
at the last unused scan position (`/dev/video-dec99`). It requires a previous
`S264` probe, no stateful H.264 result and a successful VA decoder configuration.
No device node is created. The adapter implements the client's single-stream
subset only. It accepts one H.264 access unit per MMAP buffer and copies decoded
NV12 into linear DMA-BUFs for Vulkan. HEVC and AV1 are left alone.

`make -C remote-play check` uses GBM headers and tests probe isolation and failure.
`make -C remote-play check-va` adds a hardware run with FFmpeg, libx264 and a
writable DRM render node. Only the stateless format probe is simulated.
For a live check, stream from an x86 host, verify codec 4 in the host's allowed
list and `Remote Play using VA-API H.264` in the client console, then confirm
moving video, input and a second connection after disconnecting.

## Install

    ./install-steam-arm64.py

The installer downloads Valve's stable ARM64 client (`steam_client_linuxarm64`)
from Valve's CDN (pass `--beta publicbeta` or set `AURORA_STEAM_BETA=publicbeta`
to opt in to the public beta channel), checks every archive against the size and
SHA-256 in Valve's manifest, unpacks it into `~/.local/share/Steam-ARM64`, and
creates the usual `~/.steam/root`, `~/.steam/steam` and `~/.steam/sdkarm64`
links. It refuses to overwrite an existing installation or a conflicting link.
Before each start the launch loop also points `~/.steam/bin32`, `bin64`, `sdk32`
and `sdk64` at this client. Native x86 games load `steamclient.so` through the
last two.
It also installs `steam-native4k`, its launch loop and a desktop entry under
`~/.local`; the icon is copied from the freshly installed client.

For an offline first-user installation, an operator can stage the exact Valve
manifest and all archives in an image-owned cache. Supply the manifest hash
from the reviewed image/package receipt, independently of the cache contents:

    ./install-steam-arm64.py --offline-manifest /path/to/steam_client_linuxarm64 \
      --manifest-sha256 <trusted-64-character-sha256> --downloads /path/to/archives

This route never fetches a manifest or an archive. It verifies the pinned
manifest, freezes and checks every archive's size and SHA-256 before extracting
anything, and refuses missing/partial, malformed, symlinked or mismatched cache
inputs. Archive paths and symlink targets must stay inside the extraction
directory; confined relative symlinks remain supported. Failures preserve the
cache and do not fall back to the network. The
manifest hash is an operator trust input; calculating it from an untrusted
cache does not authenticate that cache. Temporary archive snapshots require
additional free space equal to the compressed cache. The cache contains vendor
assets, not account state; the installation still belongs to the desktop user.
This project does not ship Valve assets. Offline client installation does not
supply Proton/FEX runtimes or make Steam's later operation offline.

To keep an existing client (found through `~/.steam/root`) and only install or
refresh the launcher, desktop entry and links:

    ./install-steam-arm64.py --launcher-only

Valve's top-level `steam.sh` starts the legacy x86 client, so it is not used.
The launch loop starts `steamrtarm64/steam` directly and repeats it only when
the client exits with status 42, which is the client's request to be restarted
after a self-update.

## Run

    steam-native4k

Diagnostics go to `~/.local/state/aurora-steam-native4k/console.log`. A start
that finds more than 8 MiB there keeps the last 8 MiB in `console.log.1`. Set
`AURORA_STEAM_BETA=publicbeta` to opt in to the beta client channel at launch.
Stop the client with `steam -shutdown` (or the Steam menu) rather than killing it.

## Proton

Windows games run through an ARM64 Proton build (for example GE-Proton's
`aarch64` release), which uses FEX for x86 code. See `proton/README.md` for a
Wine signal-handling fix that ARM64 Proton currently needs on CPUs that
implement SME without SVE.

**Contributing Proton/component patches:** The carried `proton/*.patch` queue
in this repository is frozen pending the 2 January 2027 update and will be
retired afterward. Open all new Proton, Wine, vkd3d-proton, DXVK and FEX pull
requests directly in `aurora-silicon/{Proton,wine,vkd3d-proton,dxvk,fex}`
instead (wired together in `aurora-silicon/Proton` `main` @ `bcef35274d`).

With Aurora Proton installed, press Play: no launch option, environment
variable or compatibility setting is needed. Steam would otherwise run Windows
games in Proton Experimental or in the tool Valve names for the title, so the
launcher makes Aurora Proton the default for every Windows game. It finds the
tool the distribution prepared, or one in Steam's `compatibilitytools.d`.
Native Linux games stay native. Your own choices stay in charge:

- A tool chosen in a game's Properties > Compatibility is used for that game.
- A default other than Aurora Proton chosen in Steam's Settings > Compatibility
  is used, from the next start of Steam, and leaves Valve's titles to Valve.
- `STEAM_COMPAT_TOOL_MAPPINGS`, the client's own variable, is left alone when
  it is already set.

Each start records the result as `Compatibility tool mappings` in
`~/.local/state/aurora-steam-native4k/console.log`.

## FEX Vulkan thunks

Windows games in Aurora Proton do not need this section: Proton is native ARM64
and already uses the host's Vulkan driver.

For x86-64/i686 games or x86-64 Proton running under `SteamLinuxRuntime_4` with
FEX, set the game's Steam Launch Options to `aurora-fex-vk %command%` to expose
the host's native ARM64 Borealis Vulkan driver through `/run/interpreter-host`
and enable FEX Vulkan thunks without modifying Valve's `FEX-Emu` files. See
`docs/fex-vulkan-thunks.md` for details and `aurora-fex-vk --check` to inspect
readiness.

## Heterogeneous core pinner

On heterogeneous Apple Silicon CPUs with distinct Super and Performance core
frequency tiers, prefix Steam Launch Options with `aurora-core-pin %command%`
(or `aurora-core-pin aurora-fex-vk %command%`) to pin critical game/render
threads to Super cores and spinning worker pools to Performance cores while
leaving shader precompile threads unpinned across all cores. Set
`AURORA_CORE_PIN=0` to disable, or run `aurora-core-pin --check` to inspect
detected tiers. See `docs/heterogeneous-core-pinner.md` for details.

## CPU limit for Cyberpunk 2077

Cyberpunk 2077 stutters when it starts workers for many CPUs. On computers with
more than eight, the launcher makes GE-Proton and Aurora Proton show it six to
eight performance cores (the most efficient ones first on laptops, or the
fastest ones first on AC-only desktops). Other games see every
CPU. Set the launch option `AURORA_CPU_TOPOLOGY=0 %command%` to turn this off, or
set `WINE_CPU_TOPOLOGY` to choose the CPUs yourself. See `docs/cpu-topology.md`.

## Aurora Play

`aurora-play` (installed next to `steam-native4k`) is a small GTK 4 launcher
that shows the installed games with their library covers. Its Stats switch
turns the MangoHud overlay on or off for every Aurora Proton game by writing
or removing the tool's `user_settings.py`. On start it also writes hidden
desktop entries (`aurora-game-<appid>.desktop`) whose `StartupWMClass` is the
game's .exe name, which is the app id Wine's Wayland driver gives the window,
so the shell shows each game by name in the app switcher.

## Licence

The launcher, installer and documentation are MIT (`LICENSES/MIT.txt`).
The patch to Wine is LGPL-2.1-or-later, matching the Wine source file
(`LICENSES/LGPL-2.1-or-later.txt`). Steam, Proton and their components are
the property of their respective owners and are not distributed here.
