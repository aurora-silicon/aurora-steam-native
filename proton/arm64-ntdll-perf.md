# Wine ARM64 / ARM64EC ntdll hot-path optimizations

This patch set targets high-frequency `ntdll` paths on ARM64 and ARM64EC
Proton builds (timekeeping, syscall dispatch, thread alerts and
`WaitOnAddress`, unwind table lookup, and `NtQueryVirtualMemory`).

## Patches

| Patch | Files | Summary |
|---|---|---|
| `wine-arm64-el0-qpc.patch` | `dlls/ntdll/time.c`, `dlls/ntdll/ntdll.spec` | EL0 `cntvctss_el0`/`cntvct_el0` fast path for `RtlQueryPerformanceCounter`, shrink-wrapped leaf entry, and private `__wine_qpc_arm64_info` export (version 1) |
| `wine-arm64-slim-syscall-dispatcher.patch` | `dlls/ntdll/unix/signal_arm64.c` | Slim ARM64 `__wine_syscall_dispatcher` fast path: drop serializing `FPCR`/`FPSR` reads, volatile NEON spills, and `msr NZCV` on normal return; hydrate FP state lazily on context/signal paths |
| `wine-arm64-alert-futex.patch` | `dlls/ntdll/unix/sync.c` | 3-state futex protocol (`0=idle`, `1=alerted`, `2=waiting`) for `NtAlertThreadByThreadId`/`NtWaitForAlertByThreadId`, inline AArch64 `svc #0` futex helper, 128-byte padded `tid_alert_entry`, and `tid_alert_blocks` bounds fix |
| `wine-arm64-futex-queue-fast-wake.patch` | `dlls/ntdll/sync.c` | 128-byte aligned `futex_queues` on ARM64/ARM64EC and `seq_cst` waiters count so `RtlWakeAddressSingle`/`RtlWakeAddressAll` skip `queue->lock` on empty buckets |
| `wine-arm64-alert-adaptive-spin.patch` | `dlls/ntdll/unix/sync.c` | Applies after `wine-arm64-alert-futex.patch`. Per-thread adaptive history-gated spin (`WINE_ALERT_SPIN_US`) in `NtWaitForAlertByThreadId` using the EL0 counter, disarming immediately on long waits (`>= 500 us`) or timeouts |
| `wine-ntdll-unwind-seqlock-cache.patch` | `dlls/ntdll/unwind.c`, `dlls/ntdll/signal_{arm,arm64,arm64ec,x86_64}.c` | 512-entry lockless seqlock cache in `RtlLookupFunctionEntry` backed by a seqlock-guarded sorted module exception directory table, generation invalidation on dynamic/module table mutations, and zero-initialized `UNWIND_HISTORY_TABLE` locals |
| `wine-ntdll-virtual-query-seqlock.patch` | `dlls/ntdll/unix/virtual.c` | Nesting-safe 64-bit `virtual_seq` seqlock and lockless value-copy view cache (256-entry direct-mapped + 16-entry ring) for current-process `NtQueryVirtualMemory(MemoryBasicInformation)` |

## Details

### EL0 QPC and `__wine_qpc_arm64_info`
`RtlQueryPerformanceCounter()` on ARM64/ARM64EC reads `cntvctss_el0` when
Linux advertises `ecv` (`FEAT_ECV`) in `/proc/cpuinfo` and falls back to
`isb` + `cntvct_el0` otherwise. At first use, it anchors the counter epoch to
`NtQueryPerformanceCounter()` with the tightest bracket and computes 128-bit
fixed-point scaling factors from `cntfrq_el0`.

- Honors `WINE_DISABLE_QPC_TSC`, `WINE_COARSE_MONOTONIC_CLOCK`, and
  `WINE_ENABLE_QPC_TSC`; leaves `KUSER_SHARED_DATA->QpcBypassEnabled`
  untouched.
- Exports a 64-byte-aligned read-only-after-init calibration block privately
  as `__wine_qpc_arm64_info` (`version = 1`, `state` in
  `{-1=DISABLED, 0=UNKNOWN, 1=INITING, 2=READY}`) on `arm64` and `arm64ec`
  so downstream emulators can inline QPC reads while respecting the same
  opt-out and initialization state.
- Caveat: like Proton's existing x86_64 `rdtsc` QPC path, the EL0 counter
  ticks across system suspend when the host counter keeps running; setting
  `WINE_DISABLE_QPC_TSC=1` reverts immediately to `NtQueryPerformanceCounter()`.

### Slim ARM64 syscall dispatcher
`__wine_syscall_dispatcher` saves only callee-saved `q8..q15` on entry and
records whether full FP/NEON + `FPCR`/`FPSR` state was saved in the existing
padding slot `frame->fp_saved` (`+0x124`, keeping `sizeof(struct syscall_frame)
== 0x330`). Normal returns (`restore_flags == 0`) restore only `x18`, `x19`,
`lr`, `sp`, and `pc`. `NtGetContextThread`, `NtSetContextThread`,
`save_syscall_entry_frame`, `usr1_handler`, and `usr2_handler` hydrate the
full FP state lazily whenever a context read/write or signal occurs.

### Thread alerts, `WaitOnAddress`, and adaptive spin
`wine-arm64-alert-futex.patch` replaces the 2-state alert futex with a
3-state protocol (`swpal` on ARMv8.2+) so `NtAlertThreadByThreadId` only
issues `FUTEX_WAKE_PRIVATE` when a waiter is actually blocked in the kernel,
replaces libc `syscall@plt` with an inline AArch64 `svc #0` helper, pads
`tid_alert_entry` to 128 bytes to eliminate cross-thread false sharing, and
fixes an off-by-one bounds check on `tid_alert_blocks`.

`wine-arm64-futex-queue-fast-wake.patch` aligns `futex_queues` buckets to
128 bytes and maintains a `seq_cst`-published waiters count so uncontended
`RtlWakeAddressSingle`/`RtlWakeAddressAll` calls skip `queue->lock`.

`wine-arm64-alert-adaptive-spin.patch` uses the spare bytes in each 128-byte
`tid_alert_entry` to spin briefly on short ping-pong waits before entering
`futex_wait`. Spinning is controlled by `WINE_ALERT_SPIN_US` (default `50` us,
clamped to `250` us, `0` disables). Any wait `>= 500` us or timeout
immediately disarms spinning, and consecutive spin misses enter cooldown to
avoid oversubscription convoys.

### Unwind and `VirtualQuery` seqlock fast paths
`wine-ntdll-unwind-seqlock-cache.patch` adds a 512-entry lockless seqlock
cache for `RtlLookupFunctionEntry` plus a seqlock-guarded sorted module
exception directory table, avoiding `LdrFindEntryForAddress` RB-tree walks
and repeated PE header parsing. Callback-backed function tables are never
cached, and all module/dynamic table mutations bump the invalidation
generation. Caller-provided `UNWIND_HISTORY_TABLE` buffers are not read
because some callers (such as `msvcrt`) pass uninitialized stack locals;
ntdll's own `UNWIND_HISTORY_TABLE` locals are zero-initialized across all
architectures.

`wine-ntdll-virtual-query-seqlock.patch` adds a nesting-safe 64-bit seqlock
(`virtual_seq`) and a value-copy view cache (`base`, `size`, `protect` —
never dereferencing `views_tree` or freeable `struct file_view` pointers
locklessly) for current-process `NtQueryVirtualMemory(MemoryBasicInformation)`.
2nd-level `pages_vprot` tables are published and read with acquire/release
semantics; misses, `SEC_RESERVE` views, and concurrent writer contention fall
back to the locked path.

## Where it applies

Verified with zero fuzz against the prepared GE-Proton11-16 Wine tree
(`proton-ge-custom` `49fb9cb2826e`, Wine commit `0be231deb686` + GE Wine
patches).

Six of the seven patches touch disjoint files and apply independently in any
order; `wine-arm64-alert-adaptive-spin.patch` applies after
`wine-arm64-alert-futex.patch`. None of the patches overlap with
`wine-arm64-sve-payload-guard.patch` or `wine-arm64ec-exception-record.patch`.

## Evidence

Built with LLVM/clang + llvm-mingw for ARM64X (`--enable-archs=arm64ec,aarch64`)
against the GE-Proton11-16 prepared Wine tree and verified for binary ABI
parity against stock GE-Proton11-16:

- `ntdll.so`: `NEEDED: [libc.so.6]`, max symbol version `GLIBC_2.38`,
  291/291 exported dynamic symbols match stock exactly.
- `ntdll.dll`: COFF-ARM64X with CHPE LoadConfig; 2,939 export entries
  (stock 2,937 + `__wine_qpc_arm64_info` in ARM64 and ARM64EC views).

Measured live on Apple M4 Max (J616c) running `ntdll-arm64-perf-test.exe`
under GE-Proton11-16-aarch64 (ARM64EC + FEX), `ALL TESTS PASSED (0 failures)`
across repeated runs:

| Check / Benchmark | Stock GE-Proton11-16 | With this patch set |
|---|---|---|
| 1M `QueryPerformanceCounter` calls | `24.81 ms` (`24.8 ns/call`) | `7.86 ms` (`7.9 ns/call`, `3.15x`) |
| 1M QPC with `WINE_DISABLE_QPC_TSC=1` (slim dispatcher only) | `24.81 ms` (`24.8 ns/call`) | `18.31–18.84 ms` (`18.3–18.8 ns/call`, `-24%`) |
| `NtAlertThreadByThreadId` ping-pong (20k rounds) | `1.92 us/rt` | `0.49 us/rt` (`3.92x`) |
| `WaitOnAddress` ping-pong (20k rounds) | `1.35 us/rt` | `0.34 us/rt` (`3.97x`) |
| 200k `RtlLookupFunctionEntry` (table=NULL & hist, + `0xA5` garbage table) | — | `5.1–5.4 ns/call`, `0` mismatches |
| 200k cached `VirtualQuery` | — | `12.0–13.6 ns/call`, `0` errors |
| 6-thread `VirtualQuery` concurrent stress (500 ms, 4 readers / 2 mutators) | — | `6.37M` queries vs `18,572` mutations, `0` errors |
| `SuspendThread` + `Get/SetThreadContext` mid-syscall FP/XMM + fault-in-syscall + VEH | — | `0` XMM/MXCSR corruptions, `xmm_ok=1`, VEH recovery pass |

## Using it

1. Prepare the GE-Proton11-16 Wine tree (including GE's Wine patch queue).
2. Apply the patches in order (or select any independent subset, keeping
   `wine-arm64-alert-futex.patch` before `wine-arm64-alert-adaptive-spin.patch`):
   ```sh
   for p in \
       wine-arm64-el0-qpc.patch \
       wine-arm64-slim-syscall-dispatcher.patch \
       wine-arm64-alert-futex.patch \
       wine-arm64-futex-queue-fast-wake.patch \
       wine-arm64-alert-adaptive-spin.patch \
       wine-ntdll-unwind-seqlock-cache.patch \
       wine-ntdll-virtual-query-seqlock.patch; do
       git apply "proton/$p"
   done
   ```
3. Regenerate Wine build metadata (`tools/make_specfiles`), configure with
   `--enable-archs=arm64ec,aarch64 --with-mingw=clang`, and build
   `make dlls/ntdll/all`.
4. Replace both `files/lib/wine/aarch64-windows/ntdll.dll` and
   `files/lib/wine/aarch64-unix/ntdll.so` in a separate copy of the
   compatibility tool.

## Running the verification test

Compile `proton/ntdll-arm64-perf-test.c` as an x86_64 Windows PE executable
with llvm-mingw and run it inside the patched ARM64EC Proton prefix:

    x86_64-w64-mingw32-clang -O2 -Wall -o ntdll-arm64-perf-test.exe proton/ntdll-arm64-perf-test.c

These patches belong upstream in Wine/Proton; this copy is carried until they
land there.
