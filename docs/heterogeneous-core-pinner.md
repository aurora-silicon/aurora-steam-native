# Heterogeneous Apple Silicon core pinner

`bin/aurora-core-pin` and `libexec/aurora-core-pinner` keep latency-critical game and render threads on top-frequency Super cores while confining spinning worker pools to lower-frequency Performance cores on heterogeneous Apple Silicon chips (such as M5 Pro / M5 Max).

## Usage

Set a game's Steam Launch Options to:

    aurora-core-pin %command%

Or combine with `aurora-fex-vk` for FEX-emulated Vulkan games:

    aurora-core-pin aurora-fex-vk %command%

Set `AURORA_CORE_PIN=0` to disable pinning without changing launch options. Run `aurora-core-pin --check` to inspect the detected CPU frequency tiers.

## How it works

1. **Dynamic tier discovery:** Reads `/sys/devices/system/cpu/cpu*/cpufreq/cpuinfo_max_freq` and splits CPUs into Super cores (`freq == max`) and Performance cores (`freq < max`). Exits as a no-op on homogeneous CPUs or if either tier has fewer than 4 cores.
2. **Descendant-scoped process tree:** `bin/aurora-core-pin` spawns `libexec/aurora-core-pinner <pid>` before `exec`ing the wrapped command in place (preserving the PID). The pinner walks `/proc/<pid>/stat` PPID links so it only inspects processes descended from that launched command and never touches unrelated system processes.
3. **Thread placement:**
   - **Super cores:** `GameThread`, `RenderThread 0`, `RHIThread`, `RHISubmissionTh`, `RHIInterruptThr`, `vkd3d_queue`, `vkd3d_fence`, `AudioMixerRende`.
   - **Performance cores:** `Background Work`, `Foreground Work`, `FChunkCacheWork`, `wine_threadpool`.
   - **Unpinned (all cores):** Shader precompile threads (`PSOPrecompilePo`, `wine:hk:reopt*`) and all other threads stay free to use every core. Linux gives a new thread the affinity of the thread that creates it, so a helper that a pinned thread starts gets back the CPUs that the threads pinned to the same group had before. With `WINE_CPU_TOPOLOGY` that is the limited set. The helper stays as it is when those threads had different CPUs, because the pinner can't see which one started it. A group also stays as it is when a thread of the process had exactly its CPUs before the first pin, as with a `WINE_CPU_TOPOLOGY` of all Performance cores. Otherwise a thread that chooses exactly one of the two groups itself, after the first pin, is widened too, once per thread name. A helper that keeps the name of a pinned thread stays pinned.
4. **Low overhead and clean exit:** Caches pinned `(tid, comm)` pairs, prunes exited TIDs, and exits automatically as soon as the parent PID terminates.
