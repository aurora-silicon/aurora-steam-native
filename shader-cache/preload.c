// SPDX-License-Identifier: MIT
// Steam recognizes Mesa single-file cache directories by renderer name.
// Let the client discover Borealis without changing the name stored in FOZ.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *(*next_strstr)(const char *, const char *);
static bool client;

__attribute__((constructor)) static void init(void)
{
    next_strstr = dlsym(RTLD_NEXT, "strstr");

    // The launcher appends this object last. Restore the previous preload
    // list before Steam builds environments for replay, runtimes or games.
    Dl_info self;
    char *preload = getenv("LD_PRELOAD");
    if (preload && dladdr(init, &self)) {
        char *last = strrchr(preload, ':');
        if (!strcmp(last ? last + 1 : preload, self.dli_fname)) {
            if (last)
                *last = '\0';
            else
                unsetenv("LD_PRELOAD");
        }
    }

    const char suffix[] = "/steamrtarm64/steam";
    char path[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", path, sizeof(path));
    client = n >= (ssize_t)sizeof(suffix) - 1 && n < PATH_MAX &&
             !memcmp(path + n - (sizeof(suffix) - 1), suffix, sizeof(suffix) - 1);
}

static bool borealis_renderer(const char *name)
{
    // Mesa uses HK_G<generation><variant>_ for the leaf directory.
    if (strncmp(name, "HK_G", 4) || name[4] < '0' || name[4] > '9')
        return false;
    name += 4;
    while (*name >= '0' && *name <= '9')
        name++;
    return name[0] >= 'A' && name[0] <= 'Z' && name[1] == '_' && !name[2];
}

// Use an alias so the libc declaration's nonnull attribute does not remove
// the null checks. Another object's constructor may run before init().
char *steam_strstr(const char *, const char *) __asm__("strstr");
char *steam_strstr(const char *haystack, const char *needle)
{
    if (!haystack || !needle)
        return NULL;
    if (client && *needle == 'T' && !strcmp(needle, "Turnip") && borealis_renderer(haystack)) {
        Dl_info caller;
        void *pc = __builtin_extract_return_addr(__builtin_return_address(0));
        if (dladdr(pc, &caller)) {
            const char *base = strrchr(caller.dli_fname, '/');
            if (!strcmp(base ? base + 1 : caller.dli_fname, "steamclient.so"))
                return (char *)haystack;
        }
    }
    if (next_strstr)
        return next_strstr(haystack, needle);
    return memmem(haystack, strlen(haystack), needle, strlen(needle));
}
