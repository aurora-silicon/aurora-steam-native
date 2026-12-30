# Native ARM64 Borealis Vulkan thunks in SteamLinuxRuntime_4

`bin/aurora-fex-vk` enables FEX Vulkan thunks (`ThunksDB_Vulkan:1`) inside Valve's `SteamLinuxRuntime_4` container without modifying any files inside Steam's `FEX-Emu` or `SteamLinuxRuntime_4` directories.

## Why a wrapper is needed

When Steam runs an x86-64/i686 game or x86-64 Proton under `SteamLinuxRuntime_4` with FEX:

1. `pressure-vessel` populates `/usr/lib/pressure-vessel/overrides/share/vulkan/icd.d/` with x86-64 and i686 guest ICDs only and writes `VK_DRIVER_FILES` / `VK_ICD_FILENAMES` to point at them.
2. `pressure-vessel` mounts the host ARM64 `/usr` read-only at `/run/interpreter-host/usr` for the emulator, so the native ARM64 Borealis driver (`/run/interpreter-host/usr/lib64/libvulkan_aurora.so`, or `libvulkan_asahi.so` before Mesa's rename) is already present inside the container.
3. Without an aarch64 ICD manifest in `VK_DRIVER_FILES`, FEX's ARM64 `libvulkan-host.so` cannot find the native ARM64 Borealis ICD when `ThunksDB_Vulkan:1` is enabled.

Editing `FEX-Emu/emulator.json` in place works until Steam updates `FEX-Emu` and overwrites it. Setting `PRESSURE_VESSEL_GRAPHICS_PROVIDER_aarch64_linux_gnu=/` is also unsuitable: `pressure-vessel` drops the host aarch64 ICD as a content duplicate of the guest x86-64 ICD on Fedora (`/usr/lib64`) and adds 32-bit x86 directories ahead of aarch64 in `LD_LIBRARY_PATH`, breaking `FEXCompatTool`.

## How `aurora-fex-vk` works

Set a game's Steam Launch Options to:

    aurora-fex-vk %command%

On launch, `aurora-fex-vk`:

1. Locates the active FEX compatibility tool (`FEX-Emu` or `FEX (Aurora)`) from the wrapped command or `STEAM_COMPAT_TOOL_PATHS`. Non-FEX launches (native ARM64 games or ARM64 `Aurora-Proton`) pass through unchanged.
2. Reads the host ARM64 Borealis ICD manifest (`/usr/share/vulkan/icd.d/aurora_icd.aarch64.json`, `asahi_icd.aarch64.json`, `aurora_icd.json`, or `asahi_icd.json`, resolving bare multiarch filenames such as `libvulkan_aurora.so` across `/usr/lib/aarch64-linux-gnu`, `/usr/lib64`, and `/usr/lib`) and generates an SLR4 ICD manifest in `${XDG_STATE_HOME:-~/.local/state}/aurora-steam-native/fex-vk/` whose `library_path` points at `/run/interpreter-host/usr/...` with the host's live `api_version`.
3. Derives an `emulator.json` from the FEX tool's own `emulator.json`, resolving relative binary paths against the FEX tool directory and setting `container_environment.VK_DRIVER_FILES` / `VK_ICD_FILENAMES` to list the native ARM64 SLR4 ICD alongside the container's x86-64/i686 `aurora_icd` and `asahi_icd` manifests.
4. Exports `PRESSURE_VESSEL_EMULATOR` (which `pressure-vessel-wrap` prefers over `STEAM_COMPAT_EMULATOR`) and appends the state directory to `PRESSURE_VESSEL_FILESYSTEMS_RO`.
5. Appends `ThunksDB_Vulkan:1` to `STEAM_COMPAT_FEX_CONFIG` when the FEX tool carries `libvulkan-host.so` and `libvulkan-guest.so` and the caller did not already specify `ThunksDB_Vulkan:`.
6. When Vulkan thunks are active, removes Valve's x86 container explicit layers (`VK_LAYER_VALVE_rpo`, `VK_LAYER_VALVE_fdm_injection`) from `VK_INSTANCE_LAYERS` and sets `ENABLE_VK_LAYER_VALVE_steam_fossilize_1=0` (set `AURORA_FEX_VK_KEEP_VALVE_LAYERS=1` to keep them).
7. Sets Apple Silicon UMA, SLR4, and Proton launch defaults unless overridden (`FEX_PROFILESTATS=0`, `FEX_DISABLETELEMETRY=1`, `PRESSURE_VESSEL_GENERATE_LOCALES=0`, `PROTON_USE_XALIA=0`, `PROTON_ENABLE_NVAPI=0`, `DOTNET_EnableWriteXorExecute=0`, `MESA_VK_WSI_PRESENT_MODE=mailbox`, and `force_host_cached` in `VKD3D_CONFIG`).
8. Fail-closed skips already-satisfied Steam `iscriptevaluator.exe` invocations (`evaluatorscript_<appid>.vdf`) when every `mode "1"` `run process` step is already recorded as `dword:00000001` in `pfx/system.reg` (checking both 64-bit and `Wow6432Node`) or points to a non-existent `process 1` binary on disk (disable with `AURORA_SKIP_SATISFIED_INSTALLSCRIPT=0` or `FEX_SKIP_SATISFIED_INSTALLSCRIPT=0`).

When `ThunksDB_Vulkan:0` or `--no-thunks` (`AURORA_FEX_VK_THUNKS=0`) is used, the emulated x86-64/i686 Vulkan loader skips the aarch64 ICD and loads the guest x86-64/i686 ICD normally.

Run `aurora-fex-vk --check` to verify host Borealis ICD and FEX thunk readiness.
