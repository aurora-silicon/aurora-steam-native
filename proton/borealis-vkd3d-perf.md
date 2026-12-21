# Borealis performance patches for vkd3d-proton

These nine patches apply cleanly in order to vkd3d-proton commit `bfdb811c6d7ccd8c6151f19532654b063a6631f2` after the existing Borealis patch stack (`vkd3d-mutable-null-types.patch` through `vkd3d-latency-critical-threads.patch`):

1. `vkd3d-borealis-device-local-suballoc.patch` (`libs/vkd3d/memory.c`)
   Respect heap `memoryTypeBits` and prefer pure `DEVICE_LOCAL` (non-`HOST_VISIBLE`) memory types in the chunk suballocator so GPU-only render targets and buffers stay on SLC-friendly device memory rather than falling back to host-visible cached types.

2. `vkd3d-borealis-ssbo-32bit-bab.patch` (`libs/vkd3d/device.c`, `libs/vkd3d/device_workarounds.c`)
   Whitelist Borealis/Honeykrisp in `vkd3d_driver_id_wraps_ssbo_32bit_before_robustness()` and enable `VKD3D_SHADER_TARGET_EXTENSION_ASSUME_PER_COMPONENT_SSBO_ROBUSTNESS` when `robustStorageBufferAccessSizeAlignment <= 4`, eliminating `ByteAddressMask` helpers and unlocking vec3 `ByteAddressBuffer` vectorization in `dxil-spirv`.

3. `vkd3d-borealis-push-cbv.patch` (`libs/vkd3d/state.c`)
   Use push descriptors for root CBVs on Borealis when `maxPushDescriptors >= 32` (and `bufferlessPushDescriptors` is advertised with `VK_EXT_descriptor_buffer`), allowing Borealis to lower root CBVs to hardware uniform/IOTO DMA instead of raw BDA loads. `VKD3D_CONFIG=force_raw_va_cbv` remains available as an override.

4. `vkd3d-borealis-pass-continuation-subsets.patch` (`libs/vkd3d/command.c`, `libs/vkd3d/vkd3d_private.h`)
   Extend `vkd3d-borealis-pass-continuations.patch` to recognize `VK_ATTACHMENT_LOAD_OP_NONE` (read-only depth/stencil continuations) alongside `LOAD_OP_LOAD` and match non-empty attachment subsets across consecutive command lists so Borealis render-pass packing can merge them.

5. `vkd3d-borealis-hoist-static-cbv.patch` (`libs/vkd3d/state.c`)
   Enable `VKD3D_HOIST_STATIC_TABLE_CBV` on Borealis when `VKD3D_RAW_VA_ROOT_DESCRIPTOR_CBV` is unset so static single-CBV descriptor tables route through push descriptors and hardware uniform DMA / preamble hoisting.

6. `vkd3d-borealis-copy-desc-vtables.patch` (`libs/vkd3d/device.c`)
   Add specialized `CopyDescriptorsSimple` descriptor-buffer vtables (`128_16_128` and `128_16_64`) matching Borealis AGX3 descriptor sizes via a constant-stride inline helper.

7. `vkd3d-query-reset-hoist-readonly.patch` (`libs/vkd3d/command.c`)
   Ignore read-only query ranges (`flags == 0`, recorded by `ResolveQueryData`) when checking `vkd3d_submission_has_query_reset_hazard()` so `ExecuteCommandLists` batches ending with `ResolveQueryData` still hoist query resets instead of interleaving `vk_query_reset_commands` between consecutive render-pass command buffers.

8. `vkd3d-borealis-general-depth-stencil.patch` (`libs/vkd3d/resource.c`)
   Prefer `VK_IMAGE_LAYOUT_GENERAL` for depth/stencil on Borealis, avoiding per-command-list DSV promote/decay barriers that turn framebuffer-local continuations into ordered barriers on aliasable placed resources.

9. `vkd3d-borealis-readback-transfer-dst.patch` (`include/private/config_flag_decl.h`, `include/private/config_flags.h`, `libs/vkd3d/command.c`, `libs/vkd3d/memory.c`, `libs/vkd3d/va_map.c`, `libs/vkd3d/vkd3d_private.h`)
   Opt-in via `VKD3D_CONFIG=readback_no_bda` (disabled by default until wider D3D12 title coverage is validated, so out-of-spec titles that bind readback buffer VAs as root descriptors or vertex buffers are unaffected). When enabled, private `D3D12_HEAP_TYPE_READBACK` global buffers are created with `VK_BUFFER_USAGE_TRANSFER_DST_BIT` only on dedicated suballocator chunks using synthetic GPU VAs above 48-bit hardware addresses (`VKD3D_SYNTHETIC_VA_BASE`), and the two internal compute-fallback writes (binary occlusion query resolve and emulated D24 depth copy) are staged through device storage scratch plus `vkCmdCopyBuffer2`. This allows Vulkan drivers to prove readback destinations cannot alias GPU-readable storage or `COPY_SOURCE` buffers. The full benefit pairs with Borealis host-side async query copy (Mesa PR pending).

## Cyberpunk view constants and reflections

Apply `vkd3d-borealis-cyberpunk-overlap.patch` after
`vkd3d-rov-sample-interlock.patch` and before the GE patches.
The package must select this patch explicitly. It uses the Cyberpunk
executable profile, Borealis queue policy and descriptor buffers.

Cyberpunk repeatedly copies 864 bytes into the same view constant buffer.
For recognized shaders that read just this prefix, give each list private
descriptor slots owned by its command allocator. At submission, copy the
current tables into those slots. A shadow cascade can use the upload
directly and skip the isolated copy and transition when a later list
in the same submission overwrites the same prefix before any other use.
The overwriting list can still use public descriptors. At a 2048 × 2048
shadow release with a separate buffer activation, allow one intervening
depth-only list after checking the allocations. Keep the activation, clear
and barriers in their recorded positions. If the overwrite or independence
checks fail, keep the copy.

For shadow views, check the upload address against the Vulkan device's
minimum uniform buffer offset alignment. Borealis can expose a 16-byte
offset, so uploads between 256-byte boundaries can also skip the copy.
Keep the public D3D12 constant buffer view and the HDR path aligned to
256 bytes. The source must still have 1024 bytes available and every
eligible shader must limit its reads to the first 864 bytes.

Track up to 4096 potentially aliasing slots per descriptor page. The
previous limit of 2048 forced large shadow lists back to the public copy.
The larger table costs 8 KiB per page. Overflow still keeps the copy.

Split the reflection classifier from its three indirect dispatches after
the argument and image transitions. When the shaders, resource transitions
and descriptor ranges match, submit the independent half-width HDR draw
before the dispatches. The full-width composite stays after both. If the
checks fail, retain the recorded order. Extra command buffers can still
cost time in this case.

Use `VKD3D_CONFIG=skip_driver_workarounds` to disable the Borealis policy.
Measure the complete configuration with Borealis compute loop optimization
enabled. A change in command order alone does not establish a frame rate gain.

## Applying and Building

`aurora-steam-native` only carries these patches. It does not build or ship vkd3d-proton, and installing it does not change the vkd3d-proton a game uses.

Which packages apply them:

- Aurora ARCH Linux ARM: `aurora-proton` 11.9-6 ([alarm-aurora#781](https://github.com/aurora-silicon/alarm-aurora/pull/781)) builds vkd3d-proton `bfdb811c`, GE-Proton11-9's own revision, with the patches selected in its `_vkd3d_patches` list. First-launch preparation installs the resulting ARM64X `d3d12.dll` and `d3d12core.dll` into `files/lib/wine/vkd3d-proton/aarch64-windows/`. Earlier `aurora-proton` releases did not.
- Fedora, NixOS and Debian packages don't apply them yet, so D3D12 games there run GE-Proton's stock vkd3d-proton.

To build by hand, apply the patches to vkd3d-proton `bfdb811c` with `patch -p1 -F0`, in the order `aurora-proton` lists them (its `_vkd3d_patches`). Run vkd3d-proton's Meson cross build with its `build-arm64x.txt` cross file, then install both `d3d12.dll` and `d3d12core.dll` into the tool's `files/lib/wine/vkd3d-proton/aarch64-windows/`. Proton copies that directory into each prefix's `system32` on every launch.

Borealis-specific policies remain gated on the Borealis driver/policy and are disabled by `VKD3D_CONFIG=skip_driver_workarounds`. The `TRANSFER_DST`-only `READBACK` heap path is separately opt-in via `VKD3D_CONFIG=readback_no_bda`.

## Controlled J616c A/B (`readback_no_bda`)

Back-to-back on Apple M4 Max (J616c) running Black Myth: Wukong (`1728x1117`, `Q=6 Cinematic`, `IQ=92`, `FG=0`, `RT=0`, identical kernel, Mesa, and FSR4 stack):

| Configuration | Runs (frames) | Arith FPS | Harm FPS | Median FT | 1% Low | CPU p99 | GPU Faults |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Without patch (`v7`) | `1796780122` (`n=3744`) | 28.00 | 25.95 | 35.97 ms | 9.90 FPS | 32.03 ms | 0 |
| With patch (`v8`, `readback_no_bda`) | `1796775423`, `1796780405` (mean `n=3958`) | 28.88 (28.82 / 28.93) | 27.81 | 35.05 ms | 19.41 FPS (19.34 / 19.47) | 28.51 ms | 0 |
| Delta | | +0.88 (+3.1%) | +1.86 (+7.2%) | -0.92 ms | +9.51 FPS (+96%) | -3.52 ms | 0 |
