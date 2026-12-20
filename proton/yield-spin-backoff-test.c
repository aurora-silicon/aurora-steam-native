/* SPDX-License-Identifier: MIT
 * Compile Wine's yield and delay implementations unchanged, substituting a
 * deterministic clock and syscall counters before the native CPU comparison.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <time.h>

typedef unsigned int NTSTATUS;
typedef int BOOLEAN;
typedef uint64_t ULONGLONG;
typedef int64_t timeout_t;
typedef struct { timeout_t QuadPart; } LARGE_INTEGER;
#define WINAPI
#define STATUS_SUCCESS 0
#define STATUS_NO_YIELD_PERFORMED 0x40000024
#define STATUS_TIMEOUT 0x102
#define STATUS_NOT_IMPLEMENTED 0xc0000002
#define TIMEOUT_INFINITE INT64_MAX
#define TICKSPERSEC 10000000
#define HAVE_SCHED_YIELD 1
#define do_fsync() 0
#define fsync_wait_objects(...) STATUS_NOT_IMPLEMENTED
#define server_wait(...) STATUS_TIMEOUT
#define NtQuerySystemTime(t) ((t)->QuadPart = 100)
#define NtQueryPerformanceCounter(t, f) ((t)->QuadPart = 100)

static int live, interrupt_sleep, switched;
static uint64_t ticks;
static unsigned int yields, samples, sleeps;
static long requested;

static uint64_t ns(clockid_t clock)
{
    struct timespec ts;
    assert(!clock_gettime(clock, &ts));
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static ULONGLONG monotonic_counter(void)
{
    return live ? ns(CLOCK_MONOTONIC_RAW) / 100 : ticks;
}

static int test_sleep(const struct timespec *delay, struct timespec *remaining)
{
    ++sleeps;
    assert(delay->tv_sec == 0 && delay->tv_nsec > 0 && delay->tv_nsec <= 1000000);
    requested = delay->tv_nsec;
    if (live) return nanosleep(delay, remaining);
    if (interrupt_sleep) { errno = EINTR; return -1; }
    ticks += requested / 100;
    return 0;
}

static int test_usage(int who, struct rusage *usage)
{
    assert(who == RUSAGE_THREAD);
    ++samples;
    if (live) return getrusage(who, usage);
    *usage = (struct rusage){ .ru_nvcsw = switched ? yields : 0 };
    return 0;
}

static int test_yield(void)
{
    ++yields;
    return live ? sched_yield() : 0;
}

/* Enable the Linux ARM64 branch after all host headers have been included. */
#ifndef __aarch64__
#define __aarch64__ 1
#endif
#define sched_yield test_yield
#define getrusage test_usage
#define nanosleep test_sleep
#include "yield.inc"

static void *short_burst(void *unused)
{
    unsigned int before = yields, slept = sleeps;
    LARGE_INTEGER zero = {0};
    (void)unused;
    for (int i = 0; i < 32; ++i)
    {
        NTSTATUS status = i % 2 ? NtYieldExecution() : NtDelayExecution(0, &zero);
        assert(status == STATUS_NO_YIELD_PERFORMED);
        ticks += 999; /* just below 100 us */
    }
    assert(yields == before + 32 && sleeps == slept);
    return NULL;
}

static void check_policy(void)
{
    LARGE_INTEGER relative = {-1}, absolute = {1}, zero = {0};
    pthread_t thread;

    for (int i = 0; i < 1000; ++i)
    {
        ticks += 1000;
        assert(NtYieldExecution() == STATUS_NO_YIELD_PERFORMED);
    }
    assert(yields == 1000 && samples == 2000 && !sleeps);
    switched = 1;
    assert(NtYieldExecution() == STATUS_SUCCESS);
    switched = 0;

    unsigned int before = yields;
    ticks += 1001;
    short_burst(NULL);
    for (int i = 0; i < 1000; ++i)
    {
        assert(NtDelayExecution(0, &zero) == STATUS_SUCCESS);
        assert(requested == (i < 4 ? 50000 : i < 8 ? 200000 : i < 16 ? 500000 : 1000000));
    }
    assert(sleeps == 1000 && yields == before + 32 && samples == 2 * yields);

    /* Keep the parent saturated while a fresh thread uses its own budget. */
    uint64_t saved = ticks;
    assert(!pthread_create(&thread, NULL, short_burst, NULL));
    assert(!pthread_join(thread, NULL));
    ticks = saved;
    assert(NtYieldExecution() == STATUS_SUCCESS && requested == 1000000);

    before = yields;
    assert(NtDelayExecution(0, &relative) == STATUS_SUCCESS);
    assert(NtDelayExecution(0, &absolute) == STATUS_SUCCESS);
    assert(NtDelayExecution(1, &zero) == STATUS_SUCCESS);
    assert(sleeps == 1001 && yields == before + 2);

    ticks += 1000; /* a full window after waking rearms all 32 fast calls */
    short_burst(NULL);
    assert(NtYieldExecution() == STATUS_SUCCESS && requested == 50000);
    before = yields;
    interrupt_sleep = 1;
    assert(NtYieldExecution() == STATUS_NO_YIELD_PERFORMED);
    assert(sleeps == 1003 && yields == before + 1);
    interrupt_sleep = 0;
    short_burst(NULL);
    puts("PASS: status, spacing, ramp, cap, thread isolation, timed waits, reset, EINTR");
}

static double measure(NTSTATUS (*fn)(void))
{
    uint64_t start = ns(CLOCK_MONOTONIC), cpu = ns(CLOCK_THREAD_CPUTIME_ID), elapsed;
    unsigned int calls = 0;
    do
    {
        fn();
        ++calls;
        elapsed = ns(CLOCK_MONOTONIC) - start;
    } while (elapsed < 3000000000ULL);
    double percent = 100.0 * (ns(CLOCK_THREAD_CPUTIME_ID) - cpu) / elapsed;
    printf("%s: %u calls in %.3f s, %.3f%% thread CPU\n",
           fn == yield_once ? "stock" : "backoff", calls, elapsed / 1e9, percent);
    return percent;
}

int main(int argc, char **argv)
{
    check_policy();
    if (argc == 1) return 0;
    assert(argc == 2 && !strcmp(argv[1], "--benchmark"));
    live = 1;
    sleeps = 0;
    double stock = measure(yield_once);
    double patched = measure(NtYieldExecution);
    /* Scheduler and timer costs vary by host. Require a large reduction. */
    printf("backoff: %u sleep requests\n", sleeps);
    if (!sleeps || patched >= stock / 10)
    {
        fputs("Expected at least a 10x CPU reduction. Check host contention.\n", stderr);
        return 1;
    }
    return 0;
}
