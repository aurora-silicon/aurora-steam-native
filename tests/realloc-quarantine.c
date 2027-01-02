// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

// Mirrors steamclient.so's 20-byte CUtlLinkedList<AppUpdateEntry_t> element
// where BStartUpdateDepotsJob() holds a raw pointer across a realloc() grow
// and then writes 0 to byte +8 and reads AppID at +0.
struct update_entry {
    uint32_t appid;
    uint32_t timestamp;
    uint8_t force_restart;
    uint8_t priority;
    uint16_t pad;
    int32_t prev;
    int32_t next;
};
_Static_assert(sizeof(struct update_entry) == 20, "AppUpdateEntry_t is 20 bytes");

static volatile sig_atomic_t sig_fired;

static void on_sigusr1(int sig)
{
    (void)sig;
    sig_fired = 1;
}

static void check_preload_env(void)
{
    const char *preload = getenv("LD_PRELOAD");
    const char *expected = getenv("EXPECTED_PRELOAD");
    if (expected) {
        if (!preload || strcmp(preload, expected) != 0) {
            fprintf(stderr, "LD_PRELOAD mismatch: got '%s', expected '%s'\n",
                    preload ? preload : "<unset>", expected);
            abort();
        }
    } else if (preload) {
        fprintf(stderr, "LD_PRELOAD should be unset, got '%s'\n", preload);
        abort();
    }
}

// Reproduces the exact BStartUpdateDepotsJob() realloc() use-after-free:
// fill tcache so freed small chunks enter glibc's fastbin/smallbin, grow the
// queue via realloc() (forcing a move with an adjacent barrier allocation),
// then write byte +8 (corrupting smallbin bk if freed) and read byte +0.
static void run_uaf_repro(bool expect_intact)
{
    enum { FILL = 32 };
    void *fill[FILL];
    void *barriers[FILL];

    // Repeat across both smallbin sizes (> max_fast, e.g. 140 bytes -> 0xa0)
    // and 20-byte queue capacities (2 -> 3 -> 4 -> 6 -> 9 elements).
    for (int round = 0; round < 24; round++) {
        size_t start_elems = (round % 2 == 0) ? 7 : 3;
        size_t start_bytes = start_elems * sizeof(struct update_entry);

        for (int i = 0; i < FILL; i++) {
            fill[i] = malloc(start_bytes);
            barriers[i] = malloc(24);
            assert(fill[i] && barriers[i]);
            memset(fill[i], 0x5a, start_bytes);
        }

        struct update_entry *queue = malloc(start_bytes);
        void *guard = malloc(24);
        assert(queue && guard);
        queue[0].appid = 1962700u;
        queue[0].timestamp = 1798388228u;
        queue[0].force_restart = 1u;
        queue[0].priority = 0u;
        queue[0].prev = -1;
        queue[0].next = 1;

        // Fill tcache and push chunks into unsorted/smallbin.
        for (int i = 0; i < FILL; i++)
            free(fill[i]);
        // Force unsorted -> smallbin binning by requesting a larger chunk.
        void *flush = malloc(4096);
        assert(flush);

        struct update_entry *volatile stale_ref = &queue[0];
        size_t grown_bytes = (start_elems + 4) * sizeof(struct update_entry);
        struct update_entry *grown = realloc(queue, grown_bytes);
        assert(grown != NULL);
        struct update_entry *stale = stale_ref;
        assert(grown != stale);
        assert(grown[0].appid == 1962700u);
        assert(grown[0].timestamp == 1798388228u);

        // Allocate a larger chunk to consolidate fastbins/unsorted into smallbin
        // if stale was actually freed by glibc.
        void *consolidate = malloc(8192);
        assert(consolidate);

        // Exact BStartUpdateDepotsJob UAF sequence:
        //   strb wzr, [x20, #8]
        //   ldr  w2,  [x20]
        stale->force_restart = 0;
        if (expect_intact) {
            assert(stale->appid == 1962700u);
            assert(stale->timestamp == 1798388228u);
        }

        // Exercise smallbin malloc/free immediately after the UAF write.
        void *probe[FILL];
        for (int i = 0; i < FILL; i++) {
            probe[i] = malloc(start_bytes);
            assert(probe[i] != NULL);
            memset(probe[i], 0x33, start_bytes);
        }
        for (int i = 0; i < FILL; i++)
            free(probe[i]);
        for (int i = 0; i < FILL; i++)
            free(barriers[i]);
        free(consolidate);
        free(flush);
        free(guard);
        free(grown);
    }
}

static void check_realloc_contract(bool active)
{
    // realloc(NULL, n)
    unsigned char *p = realloc(NULL, 40);
    assert(p != NULL);
    for (int i = 0; i < 40; i++)
        p[i] = (unsigned char)(i + 1);

    // Grow small buffer across multiple steps and verify data preservation.
    unsigned char *volatile old_ref = p;
    void *guard = malloc(24);
    assert(guard != NULL);
    p = realloc(p, 200);
    assert(p != NULL);
    if (active) {
        unsigned char *old = old_ref;
        assert(p != old);
        assert(old[0] == 1 && old[39] == 40);
    }
    for (int i = 0; i < 40; i++)
        assert(p[i] == (unsigned char)(i + 1));
    free(guard);

    // Shrink small <= 256 keeps in place under shim, preserves prefix.
    unsigned char *shrunk = realloc(p, 16);
    assert(shrunk != NULL);
    for (int i = 0; i < 16; i++)
        assert(shrunk[i] == (unsigned char)(i + 1));

    // Grow past 512, then shrink by > 2x.
    unsigned char *mid = realloc(shrunk, 1024);
    assert(mid != NULL);
    for (int i = 0; i < 16; i++)
        assert(mid[i] == (unsigned char)(i + 1));
    unsigned char *mid_shrunk = realloc(mid, 64);
    assert(mid_shrunk != NULL);
    for (int i = 0; i < 16; i++)
        assert(mid_shrunk[i] == (unsigned char)(i + 1));

    // ENOMEM must leave original buffer untouched.
    volatile size_t huge = SIZE_MAX;
    errno = 0;
    void *oom = realloc(mid_shrunk, huge);
    assert(oom == NULL);
    assert(errno == ENOMEM);
    for (int i = 0; i < 16; i++)
        assert(mid_shrunk[i] == (unsigned char)(i + 1));

    // reallocarray overflow must fail with ENOMEM and leave buffer untouched.
    volatile size_t ovf_n = (SIZE_MAX / 16) + 2;
    volatile size_t ovf_sz = 16;
    errno = 0;
    void *ovf = reallocarray(mid_shrunk, ovf_n, ovf_sz);
    assert(ovf == NULL);
    assert(errno == ENOMEM);
    for (int i = 0; i < 16; i++)
        assert(mid_shrunk[i] == (unsigned char)(i + 1));

    // realloc(ptr, 0) frees/quarantines and returns NULL.
    assert(realloc(mid_shrunk, 0) == NULL);

    // Large allocation (> 4096) passes straight through and preserves data.
    unsigned char *big = malloc(8192);
    assert(big != NULL);
    memset(big, 0xab, 8192);
    big = realloc(big, 16384);
    assert(big != NULL);
    assert(big[0] == 0xab && big[8191] == 0xab);
    free(big);

    // Bounded eviction: cycle well past 4096 quarantine slots.
    for (int i = 0; i < 8192; i++) {
        char *buf = malloc(48);
        assert(buf != NULL);
        buf[0] = (char)i;
        buf = realloc(buf, 96);
        assert(buf != NULL);
        assert(buf[0] == (char)i);
        free(buf);
    }
}

static void *worker_fn(void *arg)
{
    (void)arg;
    for (int i = 0; i < 500; i++) {
        struct update_entry *q = malloc(40);
        assert(q != NULL);
        q[0].appid = (uint32_t)(1000 + i);
        q[0].force_restart = 1;
        struct update_entry *volatile stale_ref = &q[0];
        q = realloc(q, 120);
        assert(q != NULL);
        struct update_entry *stale = stale_ref;
        stale->force_restart = 0;
        assert(stale->appid == (uint32_t)(1000 + i));
        free(q);
    }
    return NULL;
}

static void check_threads_and_fork(void)
{
    signal(SIGUSR1, on_sigusr1);

    pthread_t threads[4];
    for (int i = 0; i < 4; i++)
        assert(pthread_create(&threads[i], NULL, worker_fn, NULL) == 0);

    // Exercise fork() while worker threads are reallocating concurrently.
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        char *p = malloc(40);
        assert(p != NULL);
        p[0] = 42;
        p = realloc(p, 128);
        assert(p != NULL && p[0] == 42);
        free(p);
        _exit(0);
    }

    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    kill(getpid(), SIGUSR1);
    for (int i = 0; i < 4; i++)
        assert(pthread_join(threads[i], NULL) == 0);
    assert(sig_fired == 1);
}

int main(int argc, char **argv)
{
    assert(argc >= 2);
    const char *mode = argv[1];

    if (strcmp(mode, "repro-crash") == 0) {
        run_uaf_repro(false);
        return 0;
    }

    check_preload_env();

    if (strcmp(mode, "client") == 0) {
        check_realloc_contract(true);
        run_uaf_repro(true);
        check_threads_and_fork();
        if (argc >= 3 && strcmp(argv[2], "unused") != 0) {
            execl(argv[2], argv[2], "child", (char *)NULL);
            abort();
        }
        return 0;
    }

    if (strcmp(mode, "unrelated") == 0 || strcmp(mode, "child") == 0) {
        check_realloc_contract(false);
        return 0;
    }

    fprintf(stderr, "unknown mode: %s\n", mode);
    return 2;
}
