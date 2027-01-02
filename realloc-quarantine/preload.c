// SPDX-License-Identifier: MIT
// Valve's 64-bit Linux Steam client holds a raw pointer into its download
// scheduler's CUtlLinkedList buffer across a re-entrant ScheduleAppUpdate()
// call inside BStartUpdateDepotsJob() when a required app (such as
// SteamLinuxRuntime_4-arm64, AppID 4185400) is missing. Growing that buffer
// via realloc() immediately frees the old small chunk, and the subsequent
// byte write at offset +8 corrupts glibc's smallbin/tcache freelist metadata
// on glibc 2.41+, aborting with "free(): chunks in smallbin corrupted" or
// deadlocking inside crashhandler.so (ValveSoftware/steam-for-linux#13937,
// aurora-silicon/aurora-steam-native#94).
//
// Quarantine small buffers moved or freed by realloc() in a bounded FIFO ring
// strictly inside steamrtarm64/steam so short-lived dangling pointers remain
// valid live glibc chunks off the allocator's freelists until evicted later.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <malloc.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define QUARANTINE_SLOTS 4096u
#define QUARANTINE_MAX_BYTES 2048u
#define QUARANTINE_KEEP_INPLACE_MAX 256u

typedef void *(*realloc_fn)(void *, size_t);

static _Atomic(realloc_fn) real_realloc;
static atomic_bool active;
static _Atomic uintptr_t ring_owner;
static void *ring[QUARANTINE_SLOTS];
static size_t ring_head;

static realloc_fn resolve_realloc(void)
{
    realloc_fn fn = atomic_load_explicit(&real_realloc, memory_order_acquire);
    if (!fn) {
        union {
            void *obj;
            realloc_fn fn;
        } sym;
        sym.obj = dlsym(RTLD_NEXT, "realloc");
        fn = sym.fn;
        if (fn)
            atomic_store_explicit(&real_realloc, fn, memory_order_release);
    }
    return fn;
}

static bool is_preload_sep(char c)
{
    return c == ':' || c == ' ' || c == '\t';
}

static void strip_self_from_preload(void)
{
    Dl_info self;
    const char *preload = getenv("LD_PRELOAD");
    if (!preload || !*preload || !dladdr(strip_self_from_preload, &self) ||
        !self.dli_fname || !*self.dli_fname)
        return;

    const char *self_path = self.dli_fname;
    size_t self_len = strlen(self_path);
    size_t preload_len = strlen(preload);

    char stack_buf[4096];
    char *out = stack_buf;
    if (preload_len >= sizeof(stack_buf)) {
        out = malloc(preload_len + 1);
        if (!out)
            return;
    }

    size_t out_len = 0;
    bool removed = false;
    const char *p = preload;
    while (*p) {
        char sep = ':';
        while (*p && is_preload_sep(*p)) {
            sep = *p;
            p++;
        }
        if (!*p)
            break;
        const char *tok = p;
        while (*p && !is_preload_sep(*p))
            p++;
        size_t tok_len = (size_t)(p - tok);
        if (tok_len == self_len && memcmp(tok, self_path, self_len) == 0) {
            removed = true;
            continue;
        }
        if (out_len > 0)
            out[out_len++] = sep;
        memcpy(out + out_len, tok, tok_len);
        out_len += tok_len;
    }

    if (removed) {
        if (out_len == 0) {
            unsetenv("LD_PRELOAD");
        } else {
            out[out_len] = '\0';
            setenv("LD_PRELOAD", out, 1);
        }
    }

    if (out != stack_buf)
        free(out);
}

static void atfork_child(void)
{
    // A forked child (helper, browser, game) does not run the client's
    // download scheduler and must not contend on or free parent ring entries.
    atomic_store_explicit(&active, false, memory_order_release);
    atomic_store_explicit(&ring_owner, 0, memory_order_relaxed);
}

__attribute__((constructor)) static void init(void)
{
    resolve_realloc();
    strip_self_from_preload();

    const char suffix[] = "/steamrtarm64/steam";
    char path[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", path, sizeof(path));
    if (n >= (ssize_t)sizeof(suffix) - 1 && n < PATH_MAX &&
        memcmp(path + n - (sizeof(suffix) - 1), suffix, sizeof(suffix) - 1) == 0) {
        pthread_atfork(NULL, NULL, atfork_child);
        atomic_store_explicit(&active, true, memory_order_release);
    }
}

static bool ring_try_acquire(uintptr_t self)
{
    for (int spins = 0; spins < 10000; spins++) {
        uintptr_t expected = 0;
        if (atomic_compare_exchange_weak_explicit(
                &ring_owner, &expected, self,
                memory_order_acquire, memory_order_relaxed))
            return true;
        if (expected == self)
            return false; // Same-thread reentrancy (e.g. signal handler)
        if ((spins & 63) == 63)
            sched_yield();
    }
    return false;
}

static void quarantine_push(void *ptr)
{
    int saved_errno = errno;
    uintptr_t self = (uintptr_t)pthread_self() | 1u;
    if (!ring_try_acquire(self)) {
        errno = saved_errno;
        return;
    }

    void *evicted = ring[ring_head];
    ring[ring_head] = ptr;
    ring_head = (ring_head + 1u) & (QUARANTINE_SLOTS - 1u);
    atomic_store_explicit(&ring_owner, 0, memory_order_release);

    if (evicted)
        free(evicted);
    errno = saved_errno;
}

void *steam_realloc(void *, size_t) __asm__("realloc");
void *steam_realloc(void *ptr, size_t size)
{
    realloc_fn fn = resolve_realloc();
    if (!atomic_load_explicit(&active, memory_order_acquire) || !ptr)
        return fn ? fn(ptr, size) : NULL;

    uintptr_t self = (uintptr_t)pthread_self() | 1u;
    if (atomic_load_explicit(&ring_owner, memory_order_relaxed) == self)
        return fn ? fn(ptr, size) : NULL;

    size_t old_usable = malloc_usable_size(ptr);
    if (old_usable == 0 || old_usable > QUARANTINE_MAX_BYTES)
        return fn ? fn(ptr, size) : NULL;

    if (size == 0) {
        quarantine_push(ptr);
        return NULL;
    }

    if (size <= old_usable) {
        if (old_usable <= QUARANTINE_KEEP_INPLACE_MAX || size >= old_usable / 2u)
            return ptr;
        int saved_errno = errno;
        void *fresh = malloc(size);
        if (!fresh) {
            errno = saved_errno;
            return ptr;
        }
        memcpy(fresh, ptr, size);
        quarantine_push(ptr);
        return fresh;
    }

    void *fresh = malloc(size);
    if (!fresh)
        return NULL;
    memcpy(fresh, ptr, old_usable);
    quarantine_push(ptr);
    return fresh;
}

void *steam_reallocarray(void *, size_t, size_t) __asm__("reallocarray");
void *steam_reallocarray(void *ptr, size_t nmemb, size_t size)
{
    size_t total;
    if (__builtin_mul_overflow(nmemb, size, &total)) {
        errno = ENOMEM;
        return NULL;
    }
    return steam_realloc(ptr, total);
}
