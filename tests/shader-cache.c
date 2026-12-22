// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Build the directory probe in a separate DSO, just like the Steam client.
char *lookup(const char *, const char *) __asm__("strstr");
void probe(int active);

#ifdef CLIENT_LIBRARY
void probe(int active)
{
    const char *names[] = { "HK_G17P_", "HK_G16S_", "HK_G9A_" };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
        const char *name = names[i];
        assert(lookup(name, "Turnip") == (active ? name : NULL));
        assert(!lookup(name, "RADV"));
        assert(!lookup(name, "Turn"));
        assert(!lookup(name, "Turnip "));
        assert(lookup(name, "_G") == name + 2);
        assert(lookup(name, "") == name);
    }
    const char *other[] = { "", "HK_", "HK_GP_", "HK_G17_", "HK_G17P", "HK_G17P_foo",
                            "/HK_G17P_", "prefixHK_G17P_", "HK_G17P_/", "RADV" };
    for (size_t i = 0; i < sizeof(other) / sizeof(*other); i++)
        assert(!lookup(other[i], "Turnip"));
    const char *real = "Mesa Turnip";
    assert(lookup(real, "Turnip") == real + 5);
    if (active) {
        assert(!lookup(NULL, "Turnip"));
        assert(!lookup("HK_G17P_", NULL));
    }
}
#else
int main(int argc, char **argv)
{
    assert(argc == 3);
    int active = !strcmp(argv[1], "client");
    const char *preload = getenv("LD_PRELOAD");
    const char *expected = getenv("EXPECTED_PRELOAD");
    assert(expected ? preload && !strcmp(preload, expected) : !preload);
    // Even inside Steam, calls outside steamclient.so must be unchanged.
    assert(!lookup("HK_G17P_", "Turnip"));
    probe(active);
    if (active) {
        execl(argv[2], argv[2], "child", argv[2], (char *)NULL);
        abort();
    }
    return 0;
}
#endif
