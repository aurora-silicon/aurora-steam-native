# Rasterizer ordered views with sample interlock

Apply `vkd3d-rov-sample-interlock.patch` to vkd3d-proton commit `bfdb811c6d7ccd8c6151f19532654b063a6631f2` after the carried stack: `vkd3d-borealis-queues.patch`, `vkd3d-mutable-null-types.patch`, `vkd3d-borealis-pass-continuations.patch`, `vkd3d-skip-wbi-markers.patch`, `vkd3d-desc-gather.patch`, `vkd3d-direct-fence-wait.patch`, `vkd3d-fence-worker-skip-observed-wait.patch`, `vkd3d-latency-critical-threads.patch`, then the nine patches of `borealis-vkd3d-perf.md` in their listed order. It uses the Borealis driver check from `vkd3d-borealis-queues.patch` and adds its configuration flag after `readback_no_bda`. Build the ARM64X DLLs with `build-arm64x.txt` and install `libs/d3d12core/d3d12core.dll` at `files/lib/wine/vkd3d-proton/aarch64-windows/d3d12core.dll`, alongside its compatible `d3d12.dll` loader.

## Why

D3D12 rasterizer ordered views (ROVs) need overlapping pixel shader invocations to access them in primitive order. vkd3d-proton implements them with `VK_EXT_fragment_shader_interlock` and reports `ROVsSupported` only when the device exposes both `fragmentShaderPixelInterlock` and `fragmentShaderSampleInterlock`.

Borealis exposes sample interlock only ([`hk_physical_device.c`](https://github.com/aurora-silicon/mesa/blob/ae981682ad090a61eeafb488864b813c597925ef/src/aurora/vulkan/hk_physical_device.c#L836-L843)). Apple GPUs order overlapping fragments by covered sample. Apple defines its raster order groups the same way: "Two fragment threads are determined to overlap if they target the same framebuffer X and Y location, the same sample, and the same layer" ([Metal 2 on A11 – Raster Order Groups](https://developer.apple.com/videos/play/tech-talks/605)). Borealis lowers both interlock scopes to the same pixel wait ([`agx_compile.c`](https://github.com/aurora-silicon/mesa/blob/ae981682ad090a61eeafb488864b813c597925ef/src/aurora/compiler/agx_compile.c#L5219-L5228)), which takes no sample mask, so pixel interlock can't be widened to the whole pixel. With pixel interlock exposed, `fragment_shader_interlock.basic.*.pixel_*.4xaa.no_sample_shading` fails: two pixel-rate fragments that split one MSAA pixel run their critical sections at the same time. Without the patch, games see no ROV support on any Mac.

## What the patch does

- Adds the shader quirk `VKD3D_SHADER_QUIRK_ROV_SAMPLE_INTERLOCK` (bit 63, clear of upstream's allocations) and the configuration flag `rov_sample_interlock`.
- `d3d12_device_init_workarounds()` sets the quirk when the device has sample interlock but not pixel interlock, and either it is Borealis (the queue policy's driver-name check, so under either driver ID) or `VKD3D_CONFIG=rov_sample_interlock` is set. It logs `Running rasterizer ordered views with sample interlock.` at info level.
- `ROVsSupported` becomes sample interlock and (pixel interlock or the quirk).
- After dxil-spirv converts a shader (DXIL and DXBC alike), the quirk rewrites `FragmentShaderPixelInterlockEXT` to `FragmentShaderSampleInterlockEXT` and `PixelInterlock{Ordered,Unordered}EXT` to `SampleInterlock{Ordered,Unordered}EXT`. Each rewritten shader logs `ROV runs with sample interlock` (`VKD3D_SHADER_DEBUG=info`), and a warning when the pipeline's rasterizer sample count is above one or not known at compile time.
- The shader cache key already includes the global quirks, so SPIR-V cached by an unpatched build is not reused.

## Exactness

- Single-sampled pipelines: exact. One sample is the whole pixel.
- MSAA pipelines whose ROV shaders run per sample, or run per pixel and address ROV memory per covered sample (as vkd3d-proton's `test_rasterizer_ordered_views_*` tests do): exact.
- MSAA pipelines with pixel-rate ROV shaders that update memory shared by all samples of a pixel: fragments covering disjoint samples of an edge pixel are not ordered against each other. This is the ordering Metal's raster order groups give.

The feature level stays 12_0: 12_1 also needs conservative rasterization tier 1, which Borealis does not expose.

`VKD3D_CONFIG=skip_driver_workarounds` turns the Borealis default off, together with the other Borealis policies.
