# Render pass continuations in one staggered submission on Borealis

Apply `vkd3d-borealis-pass-continuations.patch` to vkd3d-proton commit `bfdb811c6d7ccd8c6151f19532654b063a6631f2` after `vkd3d-borealis-queues.patch`, which it extends; it applies with or without `vkd3d-mutable-null-types.patch`, before or after it. Build the ARM64X DLL with the project's `build-arm64x.txt` cross file and install `libs/d3d12core/d3d12core.dll` at `files/lib/wine/vkd3d-proton/aarch64-windows/d3d12core.dll` in the compatibility tool, as for the queue policy.

When the Borealis queue policy shares one Vulkan queue across graphics and non-graphics D3D12 queues (when the driver exposes no compute-only queue family, or under `VKD3D_CONFIG=single_queue`), while both kinds are active vkd3d staggers submissions: each command list that records a draw becomes its own `vkQueueSubmit2`. A driver can only continue a render pass across command buffers of one submission, so an engine that records one render pass over several command lists (one per worker thread) has every attachment stored and reloaded at each list boundary on a tiling GPU.

With the patch, vkd3d records for each command list the attachments of its first and last render pass instance (image views, render area, layers, view mask), whether the first loads every attachment it binds with only commands vkd3d gives no cost (resource barriers, `WriteBufferImmediate`, state) before it, and whether the list ended inside its last render pass. When a staggered chunk would end at a list whose successor in the same `ExecuteCommandLists` call continues that render pass, the successor stays in the chunk.

Only the grouping of command buffers into submissions changes: what executes and the order of the queue's command buffers do not. An extended chunk counts as one chunk for the policy's throttle, and the next chunk starts where it ends, so later chunk boundaries in the same call can fall at a different list than before. Work of the other D3D12 queues interleaves at chunk boundaries, so it waits for an extended chunk as it would for one long command list. A queue that staggers to let a higher-priority queue's work in sooner keeps its chunks as they were: the rule does not extend them.

The rule does not reach:

- lists submitted in different `ExecuteCommandLists` calls, or on different queues;
- lists split into several Vulkan command buffers, or with query-reset, cleanup or fixup command buffers between them;
- a list whose last render pass ends before `Close`, whose first pass clears or discards an attachment or is preceded by a dispatch, copy, clear or resolve, or which begins with `ExecuteIndirect` (vkd3d costs it before beginning the pass);
- lists that bind the same images through different views.

Whether the driver then runs the continued passes as one render is its own decision: anything recorded between them in the command buffers (for example a bottom-of-pipe buffer marker inside the previous list's pass) can still keep them apart.

It is part of the Borealis queue policy: it applies only where that policy does (driver name `Borealis`), and `VKD3D_CONFIG=skip_driver_workarounds` disables it with the policy.
