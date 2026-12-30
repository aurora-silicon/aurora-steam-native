// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef bool (*open_file_dialog_fn)(void *self,
                                    const char *title,
                                    const char *initial_file,
                                    const char *filters,
                                    char *out_path,
                                    int out_size,
                                    bool save_mode);

#ifdef VGUI2_MOCK
struct mock_surface {
    void *const *vtable;
};

__attribute__((noinline))
static bool stub_open_file_dialog(void *self,
                                  const char *title,
                                  const char *initial_file,
                                  const char *filters,
                                  char *out_path,
                                  int out_size,
                                  bool save_mode)
{
    (void)self;
    (void)title;
    (void)initial_file;
    (void)filters;
    (void)out_path;
    (void)out_size;
    (void)save_mode;
    return false;
}

__attribute__((noinline))
static bool real_open_file_dialog(void *self,
                                  const char *title,
                                  const char *initial_file,
                                  const char *filters,
                                  char *out_path,
                                  int out_size,
                                  bool save_mode)
{
    (void)self;
    (void)title;
    (void)initial_file;
    (void)filters;
    (void)save_mode;
    const char *msg = "/real/from-vgui2";
    if (!out_path || out_size <= (int)strlen(msg))
        return false;
    memcpy(out_path, msg, strlen(msg) + 1);
    return true;
}

static void *const vtable_stub[180] = {
    [175] = (void *)stub_open_file_dialog,
};

static void *const vtable_real[180] = {
    [175] = (void *)real_open_file_dialog,
};

static void *const vtable_v41[180] = {
    [175] = (void *)stub_open_file_dialog,
};

static struct mock_surface surface_stub = { .vtable = vtable_stub };
static struct mock_surface surface_real = { .vtable = vtable_real };
static struct mock_surface surface_v41 = { .vtable = vtable_v41 };

void *CreateInterface(const char *name, int *return_code)
{
    if (return_code)
        *return_code = 0;
    if (strcmp(name, "VGUI_Surface040") == 0) {
        const char *mode = getenv("MOCK_VGUI_REAL");
        if (mode && strcmp(mode, "1") == 0)
            return &surface_real;
        return &surface_stub;
    }
    if (strcmp(name, "VGUI_Surface041") == 0)
        return &surface_v41;
    if (return_code)
        *return_code = 1;
    return NULL;
}
#else
static bool check_page_readonly(const void *ptr)
{
    FILE *f = fopen("/proc/self/maps", "r");
    assert(f != NULL);
    uintptr_t addr = (uintptr_t)ptr;
    char line[512];
    bool found = false;
    bool readonly = false;
    while (fgets(line, sizeof(line), f)) {
        unsigned long long start = 0, end = 0;
        char perms[8] = {0};
        if (sscanf(line, "%llx-%llx %7s", &start, &end, perms) == 3) {
            if ((uintptr_t)start <= addr && addr < (uintptr_t)end) {
                found = true;
                readonly = (perms[0] == 'r' && perms[1] == '-' && perms[2] == '-');
                break;
            }
        }
    }
    fclose(f);
    assert(found);
    return readonly;
}

static bool call_open_dialog(void *iface,
                             const char *title,
                             const char *initial_file,
                             const char *filters,
                             char *out_path,
                             int out_size,
                             bool save_mode)
{
    void **vt = *(void ***)iface;
    open_file_dialog_fn fn = (open_file_dialog_fn)vt[175];
    assert(fn != NULL);
    return fn(iface, title, initial_file, filters, out_path, out_size, save_mode);
}

int main(int argc, char **argv)
{
    assert(argc >= 3);
    const char *mode = argv[1];
    const char *vgui_path = argv[2];

    if (strcmp(mode, "preload-check") == 0) {
        const char *preload = getenv("LD_PRELOAD");
        const char *expected = getenv("EXPECTED_PRELOAD");
        if (expected) {
            assert(preload != NULL);
            assert(strcmp(preload, expected) == 0);
        } else {
            assert(preload == NULL);
        }
        /* Exercise strstr so RTLD_NEXT chaining with steam-shader-cache.so is tested. */
        const char *hay = "hello world";
        assert(strstr(hay, "world") == hay + 6);
        return 0;
    }

    void *lib = dlopen(vgui_path, RTLD_NOW | RTLD_LOCAL);
    assert(lib != NULL);
    void *(*create_iface)(const char *, int *) = dlsym(lib, "CreateInterface");
    assert(create_iface != NULL);

    int rc = -1;
    if (strcmp(mode, "portal") == 0) {
        void *iface = create_iface("VGUI_Surface040", &rc);
        assert(iface != NULL && rc == 0);

        /* Verify RELRO page permissions were restored to read-only after patching. */
        void **vt = *(void ***)iface;
        assert(check_page_readonly(&vt[175]));

        /* 1. OpenFile with filters (Add Non-Steam Game -> Browse). */
        char out[512];
        static const char game_filters[] =
            "Applications\0*.desktop;*.AppImage\0All Files\0*.*\0";
        memset(out, 0, sizeof(out));
        assert(call_open_dialog(iface, "Add Non-Steam Game",
                                "/home/user/Apps/foo.desktop",
                                game_filters, out, (int)sizeof(out), false));
        assert(strcmp(out, "/opt/games/my-game.desktop") == 0);

        /* 2. OpenFile directory mode (Add Drive: save_mode=false, empty filters). */
        memset(out, 0, sizeof(out));
        assert(call_open_dialog(iface, "Select Steam Library Folder",
                                "/mnt/nvme/", "", out, (int)sizeof(out), false));
        assert(strcmp(out, "/mnt/nvme/SteamLibrary") == 0);

        /* 3. SaveFile (Export Clip: save_mode=true, initial_file + filters). */
        static const char save_filters[] = "MP4 Video\0*.mp4\0";
        memset(out, 0, sizeof(out));
        assert(call_open_dialog(iface, "Export Clip",
                                "/home/user/Videos/highlight.mp4",
                                save_filters, out, (int)sizeof(out), true));
        assert(strcmp(out, "/home/user/Videos/clip.mp4") == 0);

        /* 4. Cancel (response=1) leaves out_path untouched and returns false. */
        strcpy(out, "sentinel");
        assert(!call_open_dialog(iface, "Cancel Me", NULL,
                                 save_filters, out, (int)sizeof(out), false));
        assert(strcmp(out, "sentinel") == 0);

        /* 5. Percent-encoded UTF-8 file:// URI decoded properly. */
        memset(out, 0, sizeof(out));
        assert(call_open_dialog(iface, "Unicode Path", NULL,
                                save_filters, out, (int)sizeof(out), false));
        assert(strcmp(out, "/home/user/My Games/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e/game 1.exe") == 0);

        /* 6. Non-file URI rejected cleanly. */
        strcpy(out, "keep-me");
        assert(!call_open_dialog(iface, "Non File URI", NULL,
                                 save_filters, out, (int)sizeof(out), false));
        assert(strcmp(out, "keep-me") == 0);

        /* 7. Oversized path for output buffer rejected cleanly. */
        char small[16] = "stay";
        assert(!call_open_dialog(iface, "Too Long Path", NULL,
                                 save_filters, small, (int)sizeof(small), false));
        assert(strcmp(small, "stay") == 0);

        /* 8. Portal returning non-predicted request path re-subscribes cleanly. */
        memset(out, 0, sizeof(out));
        assert(call_open_dialog(iface, "Custom Path", NULL,
                                save_filters, out, (int)sizeof(out), false));
        assert(strcmp(out, "/tmp/from-custom-handle") == 0);

        /* 9. VGUI_Surface041 must NOT be patched even though slot 175 is a stub. */
        void *iface41 = create_iface("VGUI_Surface041", &rc);
        assert(iface41 != NULL && rc == 0);
        strcpy(out, "v41-untouched");
        assert(!call_open_dialog(iface41, "Add Non-Steam Game", NULL,
                                 game_filters, out, (int)sizeof(out), false));
        assert(strcmp(out, "v41-untouched") == 0);
        return 0;
    }

    if (strcmp(mode, "non-stub") == 0) {
        void *iface = create_iface("VGUI_Surface040", &rc);
        assert(iface != NULL && rc == 0);
        char out[256] = {0};
        assert(call_open_dialog(iface, "Add Non-Steam Game", NULL,
                                "All\0*.*\0", out, (int)sizeof(out), false));
        assert(strcmp(out, "/real/from-vgui2") == 0);
        return 0;
    }

    if (strcmp(mode, "unrelated") == 0) {
        void *iface = create_iface("VGUI_Surface040", &rc);
        assert(iface != NULL && rc == 0);
        char out[256] = "untouched";
        assert(!call_open_dialog(iface, "Add Non-Steam Game", NULL,
                                 "All\0*.*\0", out, (int)sizeof(out), false));
        assert(strcmp(out, "untouched") == 0);
        return 0;
    }

    abort();
}
#endif
