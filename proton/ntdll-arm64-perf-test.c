/* SPDX-License-Identifier: MIT
 *
 * Verification and microbenchmark harness for the ARM64/ARM64EC Wine ntdll
 * performance patch set (proton/arm64-ntdll-perf.md):
 *   1. EL0 QPC monotonicity, epoch alignment, and __wine_qpc_arm64_info export
 *   2. NtAlertThreadByThreadId / WaitOnAddress ping-pong and SRWLock/CS stress
 *   3. RtlLookupFunctionEntry seqlock cache, uninitialized UNWIND_HISTORY_TABLE
 *      safety, and dynamic/callback function table invalidation
 *   4. NtQueryVirtualMemory(MemoryBasicInformation) state transitions and
 *      6-thread concurrent read/mutation stress
 *   5. SuspendThread + Get/SetThreadContext mid-syscall FP/XMM/MXCSR
 *      preservation, fault-in-syscall, and VEH recovery
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <immintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef NTSTATUS (WINAPI *pNtQueryPerformanceCounter)(LARGE_INTEGER *, LARGE_INTEGER *);
typedef NTSTATUS (WINAPI *pNtQueryVirtualMemory)(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
typedef NTSTATUS (WINAPI *pNtDelayExecution)(BOOLEAN, const LARGE_INTEGER *);
typedef NTSTATUS (WINAPI *pNtAlertThreadByThreadId)(HANDLE);
typedef NTSTATUS (WINAPI *pNtWaitForAlertByThreadId)(const void *, const LARGE_INTEGER *);
typedef BOOL (WINAPI *pWaitOnAddress)(volatile VOID *, PVOID, SIZE_T, DWORD);
typedef VOID (WINAPI *pWakeByAddressSingle)(PVOID);
typedef VOID (WINAPI *pWakeByAddressAll)(PVOID);

struct wine_qpc_arm64_info
{
    ULONG         version;   /* +0x00: 1 */
    volatile LONG state;     /* +0x04: -1=DISABLED, 0=UNKNOWN, 1=INITING, 2=READY */
    ULONG         use_ecv;   /* +0x08 */
    ULONG         shift64;   /* +0x0c */
    ULONGLONG     base_cnt;  /* +0x10 */
    ULONGLONG     mult;      /* +0x18 */
    LONGLONG      base_qpc;  /* +0x20 */
    LONG          probes;    /* +0x28 */
};

static pNtQueryPerformanceCounter fnNtQPC;
static pNtQueryVirtualMemory fnNtQueryVirtualMemory;
static pNtDelayExecution fnNtDelayExecution;
static pNtAlertThreadByThreadId fnNtAlertThreadByThreadId;
static pNtWaitForAlertByThreadId fnNtWaitForAlertByThreadId;
static pWaitOnAddress fnWaitOnAddress;
static pWakeByAddressSingle fnWakeByAddressSingle;
static pWakeByAddressAll fnWakeByAddressAll;

static int g_failures = 0;

static void check(int cond, const char *msg)
{
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        g_failures++;
    }
}

/* ==================== TEST 1: QPC + __wine_qpc_arm64_info ==================== */
static void test_qpc(HMODULE ntdll)
{
    LARGE_INTEGER freq, q0, q1, nt0, nt1;
    ULONGLONG t0, t1;
    const int N = 1000000;
    int backwards = 0;
    const char *disable_env = getenv("WINE_DISABLE_QPC_TSC");
    const struct wine_qpc_arm64_info *qinfo =
        (const struct wine_qpc_arm64_info *)GetProcAddress(ntdll, "__wine_qpc_arm64_info");

    printf("[TEST 1] QPC + __wine_qpc_arm64_info consistency (WINE_DISABLE_QPC_TSC=%s)\n",
           disable_env ? disable_env : "<unset>");

    check(QueryPerformanceFrequency(&freq) && freq.QuadPart > 0, "QueryPerformanceFrequency > 0");

    /* Warm up + check tight monotonicity over 1M calls */
    check(QueryPerformanceCounter(&q0), "QPC initial call");
    LARGE_INTEGER prev = q0;
    for (int i = 0; i < N; i++) {
        LARGE_INTEGER cur;
        QueryPerformanceCounter(&cur);
        if (cur.QuadPart < prev.QuadPart) backwards++;
        prev = cur;
    }
    q1 = prev;
    double elapsed_ms = (double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    double ns_per_call = (double)(q1.QuadPart - q0.QuadPart) * 1e9 / ((double)freq.QuadPart * (double)N);
    printf("  1M QPC calls: %.2f ms (%.1f ns/call), backwards=%d\n", elapsed_ms, ns_per_call, backwards);
    check(backwards == 0, "1M tight QPC calls strictly monotonic");
    check(q1.QuadPart > q0.QuadPart, "QPC advanced over 1M calls");

    /* Verify __wine_qpc_arm64_info export & fields */
    if (qinfo) {
        printf("  __wine_qpc_arm64_info=%p: version=%lu state=%ld use_ecv=%lu shift64=%lu base_cnt=%llu mult=%llu base_qpc=%lld\n",
               (const void *)qinfo, (unsigned long)qinfo->version, (long)qinfo->state,
               (unsigned long)qinfo->use_ecv, (unsigned long)qinfo->shift64,
               (unsigned long long)qinfo->base_cnt, (unsigned long long)qinfo->mult,
               (long long)qinfo->base_qpc);
        check(qinfo->version == 1, "__wine_qpc_arm64_info.version == 1");
        if (disable_env && disable_env[0] && disable_env[0] != '0') {
            check(qinfo->state == -1, "__wine_qpc_arm64_info.state == DISABLED when WINE_DISABLE_QPC_TSC set");
        } else {
            check(qinfo->state == 2 || qinfo->state == -1, "__wine_qpc_arm64_info.state is READY or DISABLED");
            if (qinfo->state == 2) {
                check(qinfo->mult != 0, "__wine_qpc_arm64_info.mult != 0");
                check(qinfo->base_qpc <= q1.QuadPart, "__wine_qpc_arm64_info.base_qpc <= current QPC");
            }
        }
    } else {
        printf("  __wine_qpc_arm64_info=NULL (not present on this arch/build)\n");
        check(0, "__wine_qpc_arm64_info export resolved on ARM64/ARM64EC ntdll");
    }

    /* Compare QPC vs NtQueryPerformanceCounter and GetTickCount64 over 200 ms */
    fnNtQPC(&nt0, NULL);
    QueryPerformanceCounter(&q0);
    t0 = GetTickCount64();
    Sleep(200);
    t1 = GetTickCount64();
    QueryPerformanceCounter(&q1);
    fnNtQPC(&nt1, NULL);

    double qpc_ms = (double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    double nt_ms  = (double)(nt1.QuadPart - nt0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    double gtc_ms = (double)(t1 - t0);
    double diff_ms = qpc_ms - nt_ms;
    if (diff_ms < 0) diff_ms = -diff_ms;
    LONGLONG epoch_delta_us = ((q1.QuadPart - nt1.QuadPart) * 1000000LL) / freq.QuadPart;
    if (epoch_delta_us < 0) epoch_delta_us = -epoch_delta_us;

    printf("  200ms sleep: QPC=%.3f ms, NtQPC=%.3f ms (diff=%.4f ms), GTC64=%.0f ms, |QPC-NtQPC|=%lld us\n",
           qpc_ms, nt_ms, diff_ms, gtc_ms, (long long)epoch_delta_us);
    check(diff_ms < 2.0, "QPC vs NtQPC delta < 2 ms over 200 ms");
    check(qpc_ms > 150.0 && qpc_ms < 500.0, "QPC 200ms sleep sane");
    check(gtc_ms > 150.0 && gtc_ms < 500.0, "GetTickCount64 200ms sleep sane");
    check(epoch_delta_us < 50000, "QPC epoch aligned with NtQPC (< 50 ms)");
}

/* ==================== TEST 2: Adaptive Alert Spin Ping-Pong & Sync Stress ==================== */
struct pingpong_ctx {
    HANDLE main_tid;
    volatile HANDLE peer_tid;
    volatile LONG turn;
    volatile LONG woa_val;
    int rounds;
};

static DWORD WINAPI alert_pingpong_worker(LPVOID arg)
{
    struct pingpong_ctx *ctx = (struct pingpong_ctx *)arg;
    ctx->peer_tid = (HANDLE)(uintptr_t)GetCurrentThreadId();
    fnNtAlertThreadByThreadId(ctx->main_tid);

    for (int i = 0; i < ctx->rounds; i++) {
        fnNtWaitForAlertByThreadId(NULL, NULL);
        fnNtAlertThreadByThreadId(ctx->main_tid);
    }
    return 0;
}

static DWORD WINAPI woa_pingpong_worker(LPVOID arg)
{
    struct pingpong_ctx *ctx = (struct pingpong_ctx *)arg;
    for (int i = 0; i < ctx->rounds; i++) {
        LONG expected = i * 2;
        while (InterlockedCompareExchange(&ctx->woa_val, expected, expected) == expected)
            fnWaitOnAddress(&ctx->woa_val, &expected, sizeof(expected), INFINITE);
        InterlockedExchange(&ctx->woa_val, i * 2 + 2);
        fnWakeByAddressSingle((PVOID)&ctx->woa_val);
    }
    return 0;
}

struct sync_stress_ctx {
    volatile LONG futex_val;
    volatile LONG stop;
    volatile LONG woken;
    volatile LONG timeouts;
    SRWLOCK srw;
    CRITICAL_SECTION cs;
    volatile LONG64 shared_counter;
    volatile LONG64 cs_counter;
};

static DWORD WINAPI wait_on_addr_worker(LPVOID arg)
{
    struct sync_stress_ctx *ctx = (struct sync_stress_ctx *)arg;
    while (!InterlockedCompareExchange(&ctx->stop, 0, 0)) {
        LONG cur = ctx->futex_val;
        if (fnWaitOnAddress(&ctx->futex_val, &cur, sizeof(cur), 1)) {
            InterlockedIncrement(&ctx->woken);
        } else if (GetLastError() == ERROR_TIMEOUT) {
            InterlockedIncrement(&ctx->timeouts);
        }
    }
    return 0;
}

static DWORD WINAPI srw_cs_worker(LPVOID arg)
{
    struct sync_stress_ctx *ctx = (struct sync_stress_ctx *)arg;
    for (int i = 0; i < 20000; i++) {
        if ((i & 3) == 0) {
            AcquireSRWLockExclusive(&ctx->srw);
            ctx->shared_counter++;
            ReleaseSRWLockExclusive(&ctx->srw);
        } else {
            AcquireSRWLockShared(&ctx->srw);
            volatile LONG64 snap = ctx->shared_counter;
            (void)snap;
            ReleaseSRWLockShared(&ctx->srw);
        }
        EnterCriticalSection(&ctx->cs);
        ctx->cs_counter++;
        LeaveCriticalSection(&ctx->cs);
    }
    return 0;
}

static void test_sync_and_pingpong(void)
{
    LARGE_INTEGER freq, t0, t1;
    const char *spin_env = getenv("WINE_ALERT_SPIN_US");
    struct pingpong_ctx pp;
    struct sync_stress_ctx ctx;
    HANDLE threads[8];

    QueryPerformanceFrequency(&freq);
    printf("[TEST 2] Ping-pong NtAlertThreadByThreadId / WaitOnAddress & sync stress (WINE_ALERT_SPIN_US=%s)\n",
           spin_env ? spin_env : "<default:50>");

    /* Part A: Direct NtAlertThreadByThreadId ping-pong */
    memset(&pp, 0, sizeof(pp));
    pp.main_tid = (HANDLE)(uintptr_t)GetCurrentThreadId();
    pp.rounds = 20000;
    HANDLE pth = CreateThread(NULL, 0, alert_pingpong_worker, &pp, 0, NULL);
    check(pth != NULL, "Created alert ping-pong thread");
    if (pth) {
        fnNtWaitForAlertByThreadId(NULL, NULL); /* sync start */
        QueryPerformanceCounter(&t0);
        for (int i = 0; i < pp.rounds; i++) {
            fnNtAlertThreadByThreadId(pp.peer_tid);
            fnNtWaitForAlertByThreadId(NULL, NULL);
        }
        QueryPerformanceCounter(&t1);
        check(WaitForSingleObject(pth, 10000) == WAIT_OBJECT_0, "Alert ping-pong worker joined");
        CloseHandle(pth);
        double us_per_rt = (double)(t1.QuadPart - t0.QuadPart) * 1e6 / ((double)freq.QuadPart * pp.rounds);
        printf("  NtAlert ping-pong (%d rounds): %.2f us/round-trip\n", pp.rounds, us_per_rt);
    }

    /* Part B: Tight WaitOnAddress ping-pong */
    if (fnWaitOnAddress && fnWakeByAddressSingle && fnWakeByAddressAll) {
        pp.woa_val = 0;
        pp.rounds = 20000;
        HANDLE wth = CreateThread(NULL, 0, woa_pingpong_worker, &pp, 0, NULL);
        check(wth != NULL, "Created WaitOnAddress ping-pong thread");
        if (wth) {
            QueryPerformanceCounter(&t0);
            for (int i = 0; i < pp.rounds; i++) {
                InterlockedExchange(&pp.woa_val, i * 2 + 1);
                fnWakeByAddressSingle((PVOID)&pp.woa_val);
                LONG expected = i * 2 + 1;
                while (InterlockedCompareExchange(&pp.woa_val, expected, expected) == expected)
                    fnWaitOnAddress(&pp.woa_val, &expected, sizeof(expected), INFINITE);
            }
            QueryPerformanceCounter(&t1);
            check(WaitForSingleObject(wth, 10000) == WAIT_OBJECT_0, "WaitOnAddress ping-pong worker joined");
            CloseHandle(wth);
            double us_per_rt = (double)(t1.QuadPart - t0.QuadPart) * 1e6 / ((double)freq.QuadPart * pp.rounds);
            printf("  WaitOnAddress ping-pong (%d rounds): %.2f us/round-trip\n", pp.rounds, us_per_rt);
        }

        /* Short finite timeout after hot spin (exercises spin-timeout race & reset) */
        LARGE_INTEGER short_to;
        short_to.QuadPart = -200; /* 20 us */
        NTSTATUS st_to = fnNtWaitForAlertByThreadId(NULL, &short_to);
        check(st_to == STATUS_TIMEOUT, "20us NtWaitForAlertByThreadId timeout returns STATUS_TIMEOUT");

        /* 0ms timeout poll */
        memset(&ctx, 0, sizeof(ctx));
        InitializeSRWLock(&ctx.srw);
        InitializeCriticalSection(&ctx.cs);
        LONG zero = 0;
        BOOL ok0 = fnWaitOnAddress(&ctx.futex_val, &zero, sizeof(zero), 0);
        check(!ok0 && GetLastError() == ERROR_TIMEOUT, "WaitOnAddress 0ms timeout returns ERROR_TIMEOUT");

        for (int i = 0; i < 10000; i++) {
            fnWakeByAddressSingle((PVOID)&ctx.futex_val);
            fnWakeByAddressAll((PVOID)&ctx.futex_val);
        }

        for (int i = 0; i < 4; i++)
            threads[i] = CreateThread(NULL, 0, wait_on_addr_worker, &ctx, 0, NULL);

        for (int i = 0; i < 2000; i++) {
            InterlockedIncrement(&ctx.futex_val);
            if ((i & 7) == 0)
                fnWakeByAddressAll((PVOID)&ctx.futex_val);
            else
                fnWakeByAddressSingle((PVOID)&ctx.futex_val);
            if ((i & 63) == 0) Sleep(1);
        }

        InterlockedExchange(&ctx.stop, 1);
        InterlockedIncrement(&ctx.futex_val);
        fnWakeByAddressAll((PVOID)&ctx.futex_val);

        DWORD wait_res = WaitForMultipleObjects(4, threads, TRUE, 10000);
        check(wait_res == WAIT_OBJECT_0, "WaitOnAddress workers joined without hang");
        for (int i = 0; i < 4; i++) CloseHandle(threads[i]);
        printf("  WaitOnAddress stress: woken=%ld, timeouts=%ld\n",
               (long)ctx.woken, (long)ctx.timeouts);
        check(ctx.woken > 0, "WaitOnAddress workers received wakeups");

        LARGE_INTEGER zt;
        zt.QuadPart = 0;
        NTSTATUS st = fnNtWaitForAlertByThreadId(NULL, &zt);
        check(st == STATUS_TIMEOUT, "No stale alert on main thread");
    } else {
        memset(&ctx, 0, sizeof(ctx));
        InitializeSRWLock(&ctx.srw);
        InitializeCriticalSection(&ctx.cs);
        printf("  Skipping WaitOnAddress (exports missing)\n");
    }

    for (int i = 0; i < 8; i++)
        threads[i] = CreateThread(NULL, 0, srw_cs_worker, &ctx, 0, NULL);
    DWORD wait_res = WaitForMultipleObjects(8, threads, TRUE, 15000);
    check(wait_res == WAIT_OBJECT_0, "SRWLock/CS workers joined cleanly");
    for (int i = 0; i < 8; i++) CloseHandle(threads[i]);
    DeleteCriticalSection(&ctx.cs);

    printf("  SRWLock exclusive_counter=%lld (expected 40000), CS counter=%lld (expected 160000)\n",
           (long long)ctx.shared_counter, (long long)ctx.cs_counter);
    check(ctx.shared_counter == 40000, "SRWLock exclusive counter exact");
    check(ctx.cs_counter == 160000, "CriticalSection counter exact");
}

/* ==================== TEST 3: RtlLookupFunctionEntry cache & invalidation ==================== */
static RUNTIME_FUNCTION g_cb_rf[2];
static volatile LONG g_cb_calls = 0;
static volatile int g_cb_idx = 0;

static PRUNTIME_FUNCTION CALLBACK test_rf_callback(DWORD64 pc, PVOID context)
{
    (void)pc;
    (void)context;
    InterlockedIncrement(&g_cb_calls);
    return &g_cb_rf[g_cb_idx];
}

static __attribute__((noinline)) int dummy_unwind_target(int x)
{
    volatile int v = x * 3 + 7;
    return v;
}

static void test_unwind_lookup(void)
{
    LARGE_INTEGER freq, t0, t1;
    DWORD64 base = 0, base2 = 0;
    UNWIND_HISTORY_TABLE hist;
    const int N = 200000;

    QueryPerformanceFrequency(&freq);
    printf("[TEST 3] RtlLookupFunctionEntry cache speed, UNWIND_HISTORY_TABLE, and dynamic invalidation\n");

    DWORD64 target_pc = (DWORD64)(uintptr_t)&dummy_unwind_target;
    PRUNTIME_FUNCTION rf0 = RtlLookupFunctionEntry(target_pc, &base, NULL);
    check(rf0 != NULL && base != 0, "RtlLookupFunctionEntry resolved dummy_unwind_target");

    /* Repeated lookup speed with table == NULL */
    QueryPerformanceCounter(&t0);
    int mismatch = 0;
    for (int i = 0; i < N; i++) {
        DWORD64 b = 0;
        PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(target_pc, &b, NULL);
        if (rf != rf0 || b != base) mismatch++;
    }
    QueryPerformanceCounter(&t1);
    double ns_null = (double)(t1.QuadPart - t0.QuadPart) * 1e9 / ((double)freq.QuadPart * N);

    /* Repeated lookup speed with zero-initialized UNWIND_HISTORY_TABLE */
    memset(&hist, 0, sizeof(hist));
    QueryPerformanceCounter(&t0);
    for (int i = 0; i < N; i++) {
        DWORD64 b = 0;
        PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(target_pc, &b, &hist);
        if (rf != rf0 || b != base) mismatch++;
    }
    QueryPerformanceCounter(&t1);
    double ns_hist = (double)(t1.QuadPart - t0.QuadPart) * 1e9 / ((double)freq.QuadPart * N);

    printf("  200k RtlLookupFunctionEntry: table=NULL %.1f ns/call, table=hist %.1f ns/call, mismatch=%d\n",
           ns_null, ns_hist, mismatch);
    check(mismatch == 0, "All 400k RtlLookupFunctionEntry results exact");

    /* Uninitialized garbage UNWIND_HISTORY_TABLE safety test (must not read or crash) */
    {
        UNWIND_HISTORY_TABLE hist_garbage;
        DWORD64 b_garbage = 0;
        memset(&hist_garbage, 0xA5, sizeof(hist_garbage));
        PRUNTIME_FUNCTION rf_garbage = RtlLookupFunctionEntry(target_pc, &b_garbage, &hist_garbage);
        check(rf_garbage == rf0 && b_garbage == base,
              "Uninitialized 0xA5-filled UNWIND_HISTORY_TABLE handled safely");
    }

    /* Dynamic RtlAddFunctionTable / RtlDeleteFunctionTable invalidation test */
    void *dyn_mem = VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    check(dyn_mem != NULL, "VirtualAlloc for dynamic unwind table");
    if (dyn_mem) {
        DWORD64 dyn_base = (DWORD64)(uintptr_t)dyn_mem;
        static RUNTIME_FUNCTION tbl1[1], tbl2[1];
        tbl1[0].BeginAddress = 0x100;
        tbl1[0].EndAddress   = 0x200;
        tbl1[0].UnwindData   = 0x300;
        tbl2[0].BeginAddress = 0x100;
        tbl2[0].EndAddress   = 0x280;
        tbl2[0].UnwindData   = 0x400;

        check(RtlAddFunctionTable(tbl1, 1, dyn_base), "RtlAddFunctionTable(tbl1)");

        /* Hit repeatedly to ensure unwind_cache slot is populated */
        PRUNTIME_FUNCTION d1 = RtlLookupFunctionEntry(dyn_base + 0x140, &base2, NULL);
        check(d1 == &tbl1[0] && base2 == dyn_base, "Dynamic tbl1 found on miss");
        PRUNTIME_FUNCTION d1_hit = RtlLookupFunctionEntry(dyn_base + 0x140, &base2, NULL);
        check(d1_hit == &tbl1[0] && base2 == dyn_base, "Dynamic tbl1 found on cache hit");

        /* Delete tbl1 -> MUST invalidate cache immediately! */
        check(RtlDeleteFunctionTable(tbl1), "RtlDeleteFunctionTable(tbl1)");
        base2 = 0x1234;
        PRUNTIME_FUNCTION d_del = RtlLookupFunctionEntry(dyn_base + 0x140, &base2, NULL);
        check(d_del == NULL && base2 == 0, "Deleted tbl1 immediately invalidated from cache");

        /* Add tbl2 at same base -> MUST return tbl2, not stale tbl1! */
        check(RtlAddFunctionTable(tbl2, 1, dyn_base), "RtlAddFunctionTable(tbl2)");
        PRUNTIME_FUNCTION d2 = RtlLookupFunctionEntry(dyn_base + 0x140, &base2, NULL);
        check(d2 == &tbl2[0] && base2 == dyn_base, "Re-added tbl2 returned cleanly");
        check(RtlDeleteFunctionTable(tbl2), "RtlDeleteFunctionTable(tbl2)");

        /* Callback table MUST NOT be cached stale */
        g_cb_rf[0].BeginAddress = 0x500;
        g_cb_rf[0].EndAddress   = 0x600;
        g_cb_rf[0].UnwindData   = 0x700;
        g_cb_rf[1].BeginAddress = 0x500;
        g_cb_rf[1].EndAddress   = 0x600;
        g_cb_rf[1].UnwindData   = 0x800;
        g_cb_calls = 0;
        g_cb_idx = 0;
        DWORD64 cb_id = (dyn_base + 0x1000) | 3;
        check(RtlInstallFunctionTableCallback(cb_id, dyn_base, 0x1000, test_rf_callback, NULL, NULL),
              "RtlInstallFunctionTableCallback succeeded");
        PRUNTIME_FUNCTION cb1 = RtlLookupFunctionEntry(dyn_base + 0x520, &base2, NULL);
        g_cb_idx = 1;
        PRUNTIME_FUNCTION cb2 = RtlLookupFunctionEntry(dyn_base + 0x520, &base2, NULL);
        check(cb1 == &g_cb_rf[0] && cb2 == &g_cb_rf[1] && g_cb_calls == 2,
              "Callback function table never served stale from cache");
        check(RtlDeleteFunctionTable((PRUNTIME_FUNCTION)(uintptr_t)cb_id),
              "Deleted callback function table");

        VirtualFree(dyn_mem, 0, MEM_RELEASE);
    }
}

/* ==================== TEST 4: VirtualQuery lockless seqlock stress ==================== */
#define VQ_SLOTS 32
struct vq_stress_ctx {
    void *volatile slots[VQ_SLOTS];
    void *stable_page;
    volatile LONG stop;
    volatile LONG64 queries;
    volatile LONG64 mutations;
    volatile LONG errors;
};

static DWORD WINAPI vq_reader_worker(LPVOID arg)
{
    struct vq_stress_ctx *ctx = (struct vq_stress_ctx *)arg;
    unsigned int seed = GetCurrentThreadId() ^ 0x9e3779b9u;
    MEMORY_BASIC_INFORMATION mbi;

    while (!InterlockedCompareExchange(&ctx->stop, 0, 0)) {
        seed = seed * 1664525u + 1013904223u;
        unsigned int idx = (seed >> 16) & (VQ_SLOTS - 1);
        void *p = ctx->slots[idx];
        if (p) {
            SIZE_T r = VirtualQuery(p, &mbi, sizeof(mbi));
            if (r != sizeof(mbi)) {
                InterlockedIncrement(&ctx->errors);
            } else {
                if (mbi.BaseAddress != p || mbi.RegionSize == 0)
                    InterlockedIncrement(&ctx->errors);
                if (mbi.State == MEM_COMMIT) {
                    if (mbi.AllocationBase > mbi.BaseAddress || mbi.Protect == 0)
                        InterlockedIncrement(&ctx->errors);
                } else if (mbi.State == MEM_FREE) {
                    if (mbi.AllocationBase != NULL || mbi.Protect != PAGE_NOACCESS)
                        InterlockedIncrement(&ctx->errors);
                } else if (mbi.State != MEM_RESERVE) {
                    InterlockedIncrement(&ctx->errors);
                }
            }
        }
        /* Also hammer the stable page (must ALWAYS be MEM_COMMIT | PAGE_READWRITE | MEM_PRIVATE) */
        SIZE_T rs = VirtualQuery(ctx->stable_page, &mbi, sizeof(mbi));
        if (rs != sizeof(mbi) || mbi.BaseAddress != ctx->stable_page ||
            mbi.State != MEM_COMMIT || mbi.Protect != PAGE_READWRITE || mbi.Type != MEM_PRIVATE) {
            InterlockedIncrement(&ctx->errors);
        }
        InterlockedIncrement64(&ctx->queries);
    }
    return 0;
}

static DWORD WINAPI vq_mutator_worker(LPVOID arg)
{
    struct vq_stress_ctx *ctx = (struct vq_stress_ctx *)arg;
    unsigned int seed = GetCurrentThreadId() ^ 0x517cc1b7u;
    int half = (GetCurrentThreadId() & 1);
    int start = half ? (VQ_SLOTS / 2) : 0;
    int end = start + (VQ_SLOTS / 2);

    while (!InterlockedCompareExchange(&ctx->stop, 0, 0)) {
        for (int i = start; i < end && !InterlockedCompareExchange(&ctx->stop, 0, 0); i++) {
            seed = seed * 1664525u + 1013904223u;
            void *p = ctx->slots[i];
            if (!p) {
                p = VirtualAlloc(NULL, 65536, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
                ctx->slots[i] = p;
            } else {
                unsigned int op = (seed >> 24) & 3;
                DWORD oldp = 0;
                if (op == 0) {
                    VirtualProtect(p, 4096, PAGE_READONLY, &oldp);
                } else if (op == 1) {
                    VirtualProtect(p, 4096, PAGE_EXECUTE_READ, &oldp);
                } else if (op == 2) {
                    VirtualProtect(p, 4096, PAGE_READWRITE, &oldp);
                } else {
                    ctx->slots[i] = NULL;
                    VirtualFree(p, 0, MEM_RELEASE);
                }
            }
            InterlockedIncrement64(&ctx->mutations);
        }
    }
    for (int i = start; i < end; i++) {
        if (ctx->slots[i]) {
            VirtualFree(ctx->slots[i], 0, MEM_RELEASE);
            ctx->slots[i] = NULL;
        }
    }
    return 0;
}

static void test_virtual_query_seqlock(void)
{
    LARGE_INTEGER freq, t0, t1;
    MEMORY_BASIC_INFORMATION mbi;
    DWORD oldp = 0;
    const int N = 200000;

    QueryPerformanceFrequency(&freq);
    printf("[TEST 4] NtQueryVirtualMemory(MemoryBasicInformation) lockless seqlock speed & 6-thread stress\n");

    /* Exact state transitions: alloc -> query(cache) -> protect -> query -> decommit -> query -> free -> query */
    void *p = VirtualAlloc(NULL, 65536, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    check(p != NULL, "VirtualAlloc 64K RW");
    if (p) {
        check(VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi) &&
              mbi.State == MEM_COMMIT && mbi.Protect == PAGE_READWRITE && mbi.RegionSize == 65536,
              "VirtualQuery initial commit/RW");

        /* Repeated cached query latency */
        QueryPerformanceCounter(&t0);
        int bad = 0;
        for (int i = 0; i < N; i++) {
            if (VirtualQuery(p, &mbi, sizeof(mbi)) != sizeof(mbi) ||
                mbi.Protect != PAGE_READWRITE || mbi.RegionSize != 65536)
                bad++;
        }
        QueryPerformanceCounter(&t1);
        double ns_per_vq = (double)(t1.QuadPart - t0.QuadPart) * 1e9 / ((double)freq.QuadPart * N);
        printf("  200k cached VirtualQuery: %.1f ns/call, bad=%d\n", ns_per_vq, bad);
        check(bad == 0, "200k cached VirtualQuery exact");

        /* Protect first page -> immediately visible */
        check(VirtualProtect(p, 4096, PAGE_READONLY, &oldp) && oldp == PAGE_READWRITE,
              "VirtualProtect 4K RO");
        check(VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi) &&
              mbi.State == MEM_COMMIT && mbi.Protect == PAGE_READONLY && mbi.RegionSize == 4096,
              "VirtualQuery immediately sees PAGE_READONLY + 4K split");
        check(VirtualQuery((char *)p + 4096, &mbi, sizeof(mbi)) == sizeof(mbi) &&
              mbi.State == MEM_COMMIT && mbi.Protect == PAGE_READWRITE && mbi.RegionSize == 61440,
              "VirtualQuery immediately sees remaining 60K RW");

        /* Decommit first page -> immediately MEM_RESERVE */
        check(VirtualFree(p, 4096, MEM_DECOMMIT), "VirtualFree 4K MEM_DECOMMIT");
        check(VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi) &&
              mbi.State == MEM_RESERVE && mbi.Protect == 0 && mbi.RegionSize == 4096,
              "VirtualQuery immediately sees MEM_RESERVE");

        /* Release -> immediately MEM_FREE (zero stale view cache hit!) */
        check(VirtualFree(p, 0, MEM_RELEASE), "VirtualFree MEM_RELEASE");
        check(VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi) &&
              mbi.State == MEM_FREE && mbi.AllocationBase == NULL && mbi.Protect == PAGE_NOACCESS,
              "VirtualQuery immediately sees MEM_FREE after release");
    }

    /* 4 reader threads + 2 mutator threads concurrent stress (500 ms) */
    struct vq_stress_ctx sctx;
    memset(&sctx, 0, sizeof(sctx));
    sctx.stable_page = VirtualAlloc(NULL, 65536, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    check(sctx.stable_page != NULL, "Allocated stable_page for VQ stress");

    HANDLE rth[4], mth[2];
    for (int i = 0; i < 4; i++) rth[i] = CreateThread(NULL, 0, vq_reader_worker, &sctx, 0, NULL);
    for (int i = 0; i < 2; i++) mth[i] = CreateThread(NULL, 0, vq_mutator_worker, &sctx, 0, NULL);

    Sleep(500);
    InterlockedExchange(&sctx.stop, 1);

    check(WaitForMultipleObjects(4, rth, TRUE, 10000) == WAIT_OBJECT_0, "VQ reader threads joined");
    check(WaitForMultipleObjects(2, mth, TRUE, 10000) == WAIT_OBJECT_0, "VQ mutator threads joined");
    for (int i = 0; i < 4; i++) CloseHandle(rth[i]);
    for (int i = 0; i < 2; i++) CloseHandle(mth[i]);
    VirtualFree(sctx.stable_page, 0, MEM_RELEASE);

    printf("  6-thread VQ stress (500 ms): queries=%lld, mutations=%lld, errors=%ld\n",
           (long long)sctx.queries, (long long)sctx.mutations, (long)sctx.errors);
    check(sctx.queries > 10000 && sctx.mutations > 100, "VQ stress achieved high concurrency");
    check(sctx.errors == 0, "Zero VirtualQuery inconsistencies or crashes under concurrent mutation");
}

/* ==================== TEST 5: SuspendThread + Get/SetThreadContext FP/XMM & Fault/VEH ==================== */
struct ctx_worker_state {
    volatile LONG ready;
    volatile LONG stop;
    volatile LONG iters;
    volatile LONG xmm_corrupt;
    volatile LONG mxcsr_corrupt;
};

static DWORD WINAPI fp_syscall_worker(LPVOID arg)
{
    struct ctx_worker_state *st = (struct ctx_worker_state *)arg;
    const __m128i pat6  = _mm_set_epi32(0x11112222, 0x33334444, 0x55556666, 0x77778888);
    const __m128i pat7  = _mm_set_epi32(0xaaaa1111, 0xbbbb2222, 0xcccc3333, 0xdddd4444);
    const __m128i pat14 = _mm_set_epi32(0xdeadbeef, 0xcafebabe, 0x01234567, 0x89abcdef);
    const __m128i pat15 = _mm_set_epi32(0xfedcba98, 0x76543210, 0x5a5a5a5a, 0xa5a5a5a5);

    unsigned int orig_mxcsr = _mm_getcsr();
    unsigned int custom_mxcsr = (orig_mxcsr & ~0x6000u) | 0x6000u;
    _mm_setcsr(custom_mxcsr);

    InterlockedExchange(&st->ready, 1);

    while (!InterlockedCompareExchange(&st->stop, 0, 0)) {
        __m128i a = pat6, b = pat7, c = pat14, d = pat15;
        LARGE_INTEGER delay;
        delay.QuadPart = -1000; /* 100 us */

        __asm__ volatile("" : "+x"(a), "+x"(b), "+x"(c), "+x"(d));
        fnNtDelayExecution(FALSE, &delay);
        __asm__ volatile("" : "+x"(a), "+x"(b), "+x"(c), "+x"(d));

        __m128i diff = _mm_or_si128(
            _mm_or_si128(_mm_xor_si128(a, pat6), _mm_xor_si128(b, pat7)),
            _mm_or_si128(_mm_xor_si128(c, pat14), _mm_xor_si128(d, pat15)));
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(diff, _mm_setzero_si128())) != 0xffff)
            InterlockedIncrement(&st->xmm_corrupt);

        if ((_mm_getcsr() & 0x6000u) != 0x6000u)
            InterlockedIncrement(&st->mxcsr_corrupt);

        InterlockedIncrement(&st->iters);
    }

    _mm_setcsr(orig_mxcsr);
    return 0;
}

static volatile LONG g_veh_hits = 0;
static volatile void *g_fault_page = NULL;

static LONG CALLBACK veh_handler(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode == STATUS_ACCESS_VIOLATION &&
        g_fault_page != NULL &&
        (uintptr_t)ep->ExceptionRecord->ExceptionInformation[1] == (uintptr_t)g_fault_page) {
        DWORD old_prot = 0;
        VirtualProtect((LPVOID)g_fault_page, 4096, PAGE_READWRITE, &old_prot);
        InterlockedIncrement(&g_veh_hits);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void test_suspend_context_and_faults(void)
{
    struct ctx_worker_state st;
    memset(&st, 0, sizeof(st));

    printf("[TEST 5] SuspendThread + Get/SetThreadContext mid-syscall FP/XMM & fault-in-syscall/VEH\n");
    HANDLE th = CreateThread(NULL, 0, fp_syscall_worker, &st, 0, NULL);
    check(th != NULL, "Created FP context worker thread");
    if (th) {
        while (!InterlockedCompareExchange(&st.ready, 0, 0)) Sleep(1);

        int ok_cycles = 0;
        for (int i = 0; i < 60; i++) {
            DWORD susp = SuspendThread(th);
            check(susp != (DWORD)-1, "SuspendThread succeeded");

            CONTEXT ctx;
            memset(&ctx, 0, sizeof(ctx));
            ctx.ContextFlags = CONTEXT_FULL;
            BOOL got = GetThreadContext(th, &ctx);
            check(got, "GetThreadContext(CONTEXT_FULL) succeeded");
            if (got) {
                if (i & 1) {
                    BOOL set = SetThreadContext(th, &ctx);
                    check(set, "SetThreadContext(CONTEXT_FULL) succeeded");
                }
                ok_cycles++;
            }

            DWORD res = ResumeThread(th);
            check(res != (DWORD)-1, "ResumeThread succeeded");
            Sleep(1);
        }

        InterlockedExchange(&st.stop, 1);
        check(WaitForSingleObject(th, 5000) == WAIT_OBJECT_0, "FP context worker exited cleanly");
        CloseHandle(th);

        printf("  suspend cycles=%d, worker_iters=%ld, xmm_corrupt=%ld, mxcsr_corrupt=%ld\n",
               ok_cycles, (long)st.iters, (long)st.xmm_corrupt, (long)st.mxcsr_corrupt);
        check(st.xmm_corrupt == 0, "XMM registers preserved across mid-syscall suspend/context");
        check(st.mxcsr_corrupt == 0, "MXCSR rounding mode preserved across mid-syscall suspend/context");
        check(st.iters > 0, "FP worker completed syscall iterations");
    }

    /* Fault-in-syscall with bad output pointer (tests lockless fast path fault handling too!) */
    const __m128i sentinel = _mm_set_epi32(0x13579bdf, 0x2468ace0, 0xfeedface, 0x10203040);
    __m128i live = sentinel;
    __asm__ volatile("" : "+x"(live));

    /* Warm cache for &test_suspend_context_and_faults first, then pass bad outptr */
    MEMORY_BASIC_INFORMATION warm_mbi;
    VirtualQuery((LPCVOID)&test_suspend_context_and_faults, &warm_mbi, sizeof(warm_mbi));
    NTSTATUS st_fault = fnNtQueryVirtualMemory(GetCurrentProcess(), (PVOID)&test_suspend_context_and_faults,
                                               0, (PVOID)(uintptr_t)0x1000, sizeof(warm_mbi), NULL);
    __asm__ volatile("" : "+x"(live));
    __m128i diff = _mm_xor_si128(live, sentinel);
    int xmm_ok = (_mm_movemask_epi8(_mm_cmpeq_epi8(diff, _mm_setzero_si128())) == 0xffff);
    printf("  NtQueryVirtualMemory(cached, bad outptr) -> NTSTATUS=0x%08lx, xmm_ok=%d\n",
           (unsigned long)st_fault, xmm_ok);
    check((DWORD)st_fault == STATUS_ACCESS_VIOLATION, "Fault-in-syscall returned STATUS_ACCESS_VIOLATION");
    check(xmm_ok, "XMM preserved across fault-in-syscall return");

    /* VEH guard-page fault recovery */
    void *page = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS);
    check(page != NULL, "VirtualAlloc PAGE_NOACCESS succeeded");
    if (page) {
        g_fault_page = page;
        PVOID h = AddVectoredExceptionHandler(1, veh_handler);
        volatile DWORD *p = (volatile DWORD *)page;
        *p = 0x12345678u;
        DWORD readback = *p;
        RemoveVectoredExceptionHandler(h);
        g_fault_page = NULL;
        VirtualFree(page, 0, MEM_RELEASE);
        printf("  VEH recovery: hits=%ld, readback=0x%08lx\n",
               (long)g_veh_hits, (unsigned long)readback);
        check(g_veh_hits == 1 && readback == 0x12345678u, "VEH recovered write fault cleanly");
    }
}

int main(void)
{
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    HMODULE kbase = GetModuleHandleA("kernelbase.dll");
    if (!kbase) kbase = LoadLibraryA("kernelbase.dll");

    fnNtQPC = (pNtQueryPerformanceCounter)GetProcAddress(ntdll, "NtQueryPerformanceCounter");
    fnNtQueryVirtualMemory = (pNtQueryVirtualMemory)GetProcAddress(ntdll, "NtQueryVirtualMemory");
    fnNtDelayExecution = (pNtDelayExecution)GetProcAddress(ntdll, "NtDelayExecution");
    fnNtAlertThreadByThreadId = (pNtAlertThreadByThreadId)GetProcAddress(ntdll, "NtAlertThreadByThreadId");
    fnNtWaitForAlertByThreadId = (pNtWaitForAlertByThreadId)GetProcAddress(ntdll, "NtWaitForAlertByThreadId");
    if (kbase) {
        fnWaitOnAddress = (pWaitOnAddress)GetProcAddress(kbase, "WaitOnAddress");
        fnWakeByAddressSingle = (pWakeByAddressSingle)GetProcAddress(kbase, "WakeByAddressSingle");
        fnWakeByAddressAll = (pWakeByAddressAll)GetProcAddress(kbase, "WakeByAddressAll");
    }

    check(fnNtQPC && fnNtQueryVirtualMemory && fnNtDelayExecution &&
          fnNtAlertThreadByThreadId && fnNtWaitForAlertByThreadId,
          "Resolved ntdll exports");

    test_qpc(ntdll);
    test_sync_and_pingpong();
    test_unwind_lookup();
    test_virtual_query_seqlock();
    test_suspend_context_and_faults();

    if (g_failures == 0) {
        printf("\nALL TESTS PASSED (0 failures)\n");
        return 0;
    } else {
        fprintf(stderr, "\nFAILED: %d failure(s)\n", g_failures);
        return 1;
    }
}
