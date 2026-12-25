# Wine ARM64 / ARM64EC ntdll hot-path optimizations

This patch set targets high-frequency `ntdll` paths on ARM64 and ARM64EC
Proton builds (timekeeping, syscall dispatch, cooperative yields, thread alerts and
`WaitOnAddress`, unwind table lookup, and `NtQueryVirtualMemory`).

## Patches

| Patch | Files | Summary |
|---|---|---|
| `wine-arm64-el0-qpc.patch` | `dlls/ntdll/time.c`, `dlls/ntdll/ntdll.spec` | EL0 `cntvctss_el0`/`cntvct_el0` fast path for `RtlQueryPerformanceCounter`, shrink-wrapped leaf entry, and private `__wine_qpc_arm64_info` export (version 1) |
| `wine-arm64-slim-syscall-dispatcher.patch` | `dlls/ntdll/unix/signal_arm64.c` | Slim ARM64 `__wine_syscall_dispatcher` fast path: drop serializing `FPCR`/`FPSR` reads, volatile NEON spills, and `msr NZCV` on normal return; capture live volatile FP/NEON on direct `NtGetContextThread`/`NtSetContextThread`/trace entry and hydrate lazily on signal/C paths |
| `wine-arm64-fast-emulation-return.patch` | `dlls/ntdll/unix/signal_arm64.c` | Applies after `wine-arm64-slim-syscall-dispatcher.patch`. Clear stale `RESTORE_FLAGS_EMULATION` on native exception/APC/init dispatcher redirects and return directly in userspace to `KiUserEmulationDispatcher` on `NtContinue` instead of raising `SIGUSR2`, with `suspend_seq` seqlock and stack/FP fallback guards |
| `wine-arm64-alert-futex.patch` | `dlls/ntdll/unix/sync.c` | 3-state futex protocol (`0=idle`, `1=alerted`, `2=waiting`) for `NtAlertThreadByThreadId`/`NtWaitForAlertByThreadId`, inline AArch64 `svc #0` futex helper, 128-byte padded `tid_alert_entry` preserving full 67M addressable TID range, and `tid_alert_blocks` bounds fix |
| `wine-arm64-futex-queue-fast-wake.patch` | `dlls/ntdll/sync.c` | 128-byte aligned `futex_queues` on ARM64/ARM64EC and `seq_cst` waiters count so `RtlWakeAddressSingle`/`RtlWakeAddressAll` skip `queue->lock` on empty buckets |
| `wine-arm64-alert-adaptive-spin.patch` | `dlls/ntdll/unix/sync.c` | Applies after `wine-arm64-alert-futex.patch`. Per-thread adaptive history-gated spin (`WINE_ALERT_SPIN_US`) in `NtWaitForAlertByThreadId` using the EL0 counter, disarming immediately on long waits (`>= 500 us`) and all timeouts (including zero-timeout polls) |
| `wine-arm64-yield-spin-backoff.patch` | `dlls/ntdll/unix/{sync.c,server.c,unix_private.h}` | Bound sustained explicit yields on Linux ARM64 while preserving internal wait yields |
| `wine-ntdll-unwind-seqlock-cache.patch` | `dlls/ntdll/unwind.c`, `dlls/ntdll/signal_{arm,arm64,arm64ec,x86_64}.c` | 512-entry lockless seqlock cache in `RtlLookupFunctionEntry` backed by a seqlock-guarded sorted module exception directory table, generation invalidation on dynamic/module table mutations, precedence clamping against earlier dynamic tables/modules, and zero-initialized `UNWIND_HISTORY_TABLE` locals |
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
- Cross-process suspend epoch behavior: while awake, all processes anchor to
  `NtQueryPerformanceCounter()` (`CLOCK_MONOTONIC_RAW`) within ~1–2 us and
  agree across processes (verified by the `--qpc-child` check in
  `ntdll-arm64-perf-test.c`). On hosts where `CNTVCT_EL0` continues ticking
  across system suspend while `CLOCK_MONOTONIC_RAW` pauses, a process
  calibrated before suspend advances by the sleep interval through
  `CNTVCT_EL0`, whereas a process calibrated after wake anchors to post-wake
  `CLOCK_MONOTONIC_RAW` (the same trade-off as GE-Proton's x86_64 `rdtsc`
  QPC path when the host TSC advances across suspend). Workloads that compare
  raw QPC timestamps across processes spanning a suspend boundary can set
  `WINE_DISABLE_QPC_TSC=1` to keep all processes on `NtQueryPerformanceCounter()`.

### Slim ARM64 syscall dispatcher and fast emulation return
`__wine_syscall_dispatcher` saves only callee-saved `q8..q15` on entry and
records whether full FP/NEON + `FPCR`/`FPSR` state was saved in the existing
padding slot `frame->fp_saved` (`+0x124`, keeping `sizeof(struct syscall_frame)
== 0x330`). Normal returns (`restore_flags == 0`) restore only `x18`, `x19`,
`lr`, `sp`, and `pc`.

Direct syscall entries to `NtGetContextThread`, `NtSetContextThread`, and
syscall tracing (`trace_syscall`) run a small assembly trampoline
(`save_syscall_frame_fp`) before C code executes, capturing live volatile
`q0..q7`, `q16..q31`, `FPCR`, and `FPSR` into `frame` (with `SIGUSR1`
midpoint hydration and PC advance in `usr1_handler`) so same-thread
`NtGetContextThread(CONTEXT_FLOATING_POINT)` returns the caller's live
volatile FP registers and partial `CONTEXT_ARM64_FLOATING_POINT_LOW`/`HIGH`
updates never zero the unrequested bank. C callers and signal handlers
(`save_syscall_entry_frame`, `usr1_handler`, `usr2_handler`) hydrate lazily
without zeroing live registers, while `NtGetContextThread` and
`NtSetContextThread` remain default-visibility exports in `ntdll.so`.

`fp_saved` must be set before anything changes the FP state in the frame.
While it is 0, `SIGUSR1` (thread suspend) saves the live registers there, so
`nt_set_context_thread` saves them first even when a full context replaces
them all. This covers `NtContinue`, `NtRaiseException` and APC delivery, which
call it from C. C code must save through `save_syscall_frame_fp`:
`usr1_handler` can finish that routine if the signal lands inside it.

The normal return skips `x20..x28` because C functions preserve them. A
`CONTEXT_INTEGER` update changes them in the frame, so it sets
`RESTORE_FLAGS_NONVOLATILE` to force the full return.

`wine-arm64-fast-emulation-return.patch` (stacked on
`wine-arm64-slim-syscall-dispatcher.patch`) eliminates the `raise(SIGUSR2)`
round-trip on both halves of ARM64EC exception/APC delivery and `NtContinue`
to emulated code: it clears stale `RESTORE_FLAGS_EMULATION` in
`call_user_exception_dispatcher`, `call_user_apc_dispatcher`, and
`init_syscall_frame` when `frame->pc` is redirected to a native dispatcher,
and handles `RESTORE_FLAGS_EMULATION` returns via `prepare_emulation_return`
plus a dedicated `__wine_syscall_dispatcher_emulation_return` tail that
restores hardware `FPCR`/`FPSR` with compare-before-`msr` before branching
(`ret x16`) to `KiUserEmulationDispatcher`. Missing
`ChpeV2CpuAreaInfo->SuspendDoorbell`, unhydrated `!frame->fp_saved`,
mismatched `x18`, out-of-bounds `[StackLimit, StackBase]` stacks, and
`SIGUSR1` redirects to native code all fall back to `raise(SIGUSR2)`.

### Thread alerts, `WaitOnAddress`, and adaptive spin
`wine-arm64-alert-futex.patch` replaces the 2-state alert futex with a
3-state protocol (`swpal` on ARMv8.2+) so `NtAlertThreadByThreadId` only
issues `FUTEX_WAKE_PRIVATE` when a waiter is actually blocked in the kernel,
replaces libc `syscall@plt` with an inline AArch64 `svc #0` helper, pads
`tid_alert_entry` to 128 bytes to eliminate cross-thread false sharing while
preserving `TID_ALERT_BLOCK_SIZE = 65536 / sizeof(LONG)` (`16384` entries per
lazily demand-paged block, maintaining the full 67M addressable TID range and
identical block indices such as `0x800004 -> block 128`), and fixes an
off-by-one bounds check on `tid_alert_blocks`.

`wine-arm64-futex-queue-fast-wake.patch` aligns `futex_queues` buckets to
128 bytes and maintains a `seq_cst`-published waiters count so uncontended
`RtlWakeAddressSingle`/`RtlWakeAddressAll` calls skip `queue->lock`.

`wine-arm64-alert-adaptive-spin.patch` uses the spare bytes in each 128-byte
`tid_alert_entry` to spin briefly on short ping-pong waits before entering
`futex_wait`. Spinning is controlled by `WINE_ALERT_SPIN_US` (default `50` us,
clamped to `250` us, `0` disables). Any wait `>= 500` us and every timeout
return (including zero-timeout polls) immediately disarm spinning, and
consecutive spin misses enter cooldown to avoid oversubscription convoys.

### Cooperative yields

On Linux ARM64, `SwitchToThread()` calls `NtYieldExecution()`. Non-alertable
`Sleep(0)` reaches the same function through `NtDelayExecution()`. Wine samples
`getrusage(RUSAGE_THREAD)` before and after `sched_yield()` to compare voluntary
and involuntary context switches. If neither count changes, Wine returns
`STATUS_NO_YIELD_PERFORMED`. A thread repeatedly polling an idle queue can
therefore spend a core on three system calls per iteration.

`wine-arm64-yield-spin-backoff.patch` enables backoff by default. Each thread
tracks its own streak and Wine monotonic timestamp. The first 32 calls keep
Wine's original yield and return status, with one extra clock read and no
sleep. A gap of at least 100 µs starts a new streak. For shorter gaps the
requested sleep is 50 µs on calls 33–1032 and 1 ms thereafter. The counter
saturates. Actual wakeup time depends on the scheduler.

The caller may be waiting for a lock, or for a job that the current frame
needs, and it only notices the end of that wait after the sleep. With the
usual timer slack, 1000 sleeps of 50 µs take about 0.1 s, longer than a frame
of any playable game. Only a thread that is really idle gets to the long sleep.

A completed sleep returns `STATUS_SUCCESS` and timestamps the wakeup so the
sleep itself cannot reset the streak. An interrupted or failed sleep clears
the streak and falls back to Wine's original yield without retrying. Timed
delays and internal server timeout yields use that original path directly.
Alertable delays keep their existing wait handling. This is a timing
heuristic. Any thread sustaining the same pattern can incur the delay,
including a latency-sensitive thread. No preload library or configuration
is required.

### Unwind and `VirtualQuery` seqlock fast paths
`wine-ntdll-unwind-seqlock-cache.patch` adds a 512-entry lockless seqlock
cache for `RtlLookupFunctionEntry` plus a seqlock-guarded sorted module
exception directory table, avoiding `LdrFindEntryForAddress` RB-tree walks
and repeated PE header parsing. Callback-backed function tables are never
cached, all module/dynamic table mutations bump the invalidation generation,
and cached dynamic table intervals are clamped against earlier dynamic tables
and loaded modules so a warm cache entry can never shadow a higher-precedence
callback or table sharing the same hash slot. Caller-provided
`UNWIND_HISTORY_TABLE` buffers are not read because some callers (such as
`msvcrt`) pass uninitialized stack locals; ntdll's own `UNWIND_HISTORY_TABLE`
locals are zero-initialized across all architectures.

`wine-ntdll-virtual-query-seqlock.patch` adds a nesting-safe 64-bit seqlock
(`virtual_seq`) and a value-copy view cache (`base`, `size`, `protect` —
never dereferencing `views_tree` or freeable `struct file_view` pointers
locklessly) for current-process `NtQueryVirtualMemory(MemoryBasicInformation)`.
2nd-level `pages_vprot` tables are published and read with acquire/release
semantics; misses, `SEC_RESERVE` views, and concurrent writer contention fall
back to the locked path.

## Where it applies

The original seven optimizations were verified with zero fuzz against the
prepared GE-Proton11-16 Wine tree (`proton-ge-custom` `49fb9cb2826e`, Wine
`0be231deb686` plus GE patches). Apply `wine-arm64-alert-adaptive-spin.patch`
after `wine-arm64-alert-futex.patch`.

### GE-Proton11-9

On Valve Wine `981e2f0b` with GE's patches and Staging `6cc805ea`, apply
the SVE guard first. The dispatcher uses Wine's own context copies. This
tree only defines the full floating-point flag, while 11-16 also supports
partial updates. Both trees use the same dispatcher patch.

For the Unix library apply, in order, `wine-arm64-alert-futex.patch`,
`wine-arm64-alert-adaptive-spin.patch`, `wine-arm64-slim-syscall-dispatcher.patch`,
`wine-ntdll-virtual-query-seqlock.patch` and `wine-uninterrupted-section-abort.patch`.

For the PE library use `wine-arm64-el0-qpc.patch`,
`ge-proton11-9/wine-arm64-futex-queue-fast-wake.patch` and
`wine-ntdll-unwind-seqlock-cache.patch`. The 11-9 queue variant pairs
the waiter's acquire load with a release after removing the entry and
decrementing the count. Wake-all must copy the thread ID before the
release because the stack entry can then disappear. Keep the top-level
queue patch for 11-16. Skip the [exception record patch](arm64ec-exception-record.md)
on 11-9.

Build both PE views with `--enable-archs=arm64ec,aarch64` and run
`python3 proton/ge-proton11-9/verify-ntdll.py STOCK/ntdll.dll BUILT/ntdll.dll`
with an ARM64X-aware `llvm-readobj` on PATH. This checks both views for
CHPE metadata, no imports and exactly one extra QPC export per view.
Run the distribution's normal Unix ABI and ARM64X thunk inventory checks
as well. On GE-Proton11-9 the inventory must still cover 2,334 thunks
in 31 DLLs and exclude `ntdll.dll`.

### Build wiring for yield backoff

The standalone `proton/build-guarded-ntdll.sh` builds GE-Proton11-7 with
the SVE guard and yield backoff. It verifies the two patch digests against
`guarded-proton-source-lock.json` and runs the deterministic yield tests
before compiling the library.

For Fedora's Aurora-Proton11-9, use the package's GE source `01bfbf67b354`,
Valve Wine `981e2f0b9007` and Staging `6cc805ea5713`. Keep the package's
pinned patch set (`aurora-steam-native` `44e93652cd06` for release 10) and
append `wine-arm64-yield-spin-backoff.patch` to the patch list passed to
`build-ntdll.sh`. The patch applies with zero fuzz on both prepared trees.
Only the Unix `dlls/ntdll/ntdll.so` target needs rebuilding for this change.
Run the package's `verify-proton.py STOCK/ntdll.so BUILT/ntdll.so` before
testing in a separate copy of the matching compatibility tool. The standalone
builder does not update distribution packages.

The patches split by side:

- Unix side (a `ntdll.so` rebuild): `wine-arm64-slim-syscall-dispatcher.patch`,
  `wine-arm64-fast-emulation-return.patch`, `wine-arm64-alert-futex.patch`,
  `wine-arm64-alert-adaptive-spin.patch`, `wine-arm64-yield-spin-backoff.patch`
  and `wine-ntdll-virtual-query-seqlock.patch`.
- PE side (an ARM64X `ntdll.dll` rebuild): `wine-arm64-el0-qpc.patch`,
  `wine-arm64-futex-queue-fast-wake.patch` and
  `wine-ntdll-unwind-seqlock-cache.patch`.

## GE-Proton11-16 evidence before yield backoff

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

## Using the original seven patches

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

## Testing yield backoff

On Linux, point the test at the prepared, patched Wine source directory.

    proton/test-yield-spin-backoff.sh /path/to/ge/wine
    proton/test-yield-spin-backoff.sh /path/to/ge/wine --benchmark

The script compiles the actual yield and delay functions from `sync.c` into
`yield-spin-backoff-test.c` with a native C compiler. A simulated clock tests
the threshold, reset boundary, sleep cap, thread isolation, interrupt handling
and wait paths. The optional benchmark uses real Linux calls and compares
thread CPU time against elapsed time for three seconds per path. Run it on a
quiet CPU. Scheduler contention can already throttle the baseline. This
measurement covers the Unix loop only and needs separate validation under
the target runtime.

`tests/test-yield-spin-backoff.py` needs no Wine tree and runs in CI. It compiles
`NtYieldExecution()` from the patch and checks how late a caller notices the end
of waits from 0.1 to 33 ms, and that an idle thread still gets to the long sleep.

## Running the verification test

Compile `proton/ntdll-arm64-perf-test.c` with llvm-mingw for x86_64 (ARM64EC
prefix) and/or native ARM64 and run it inside the patched Proton prefix:

    x86_64-w64-mingw32-clang -O2 -Wall -Wextra -o ntdll-arm64-perf-test.exe proton/ntdll-arm64-perf-test.c
    aarch64-w64-mingw32-clang -O2 -Wall -Wextra -o ntdll-arm64-perf-test-arm64.exe proton/ntdll-arm64-perf-test.c

These patches belong upstream in Wine/Proton; this copy is carried until they
land there.
