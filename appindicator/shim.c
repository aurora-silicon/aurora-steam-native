// SPDX-License-Identifier: MIT
// Compatibility shim providing libappindicator.so.1 on distributions that only
// ship GTK 3 libayatana-appindicator3.so.1 (or libappindicator3.so.1).
//
// Valve's native ARM64 Steam client builds its tray menu with GTK 2
// (libgtk-x11-2.0.so.0) in a local dlopen scope and dlopens libappindicator.so.1.
// Loading a GTK 3 appindicator library directly lets GTK 3 register GTypes such
// as GdkDisplayManager that GTK 2 already registered, crashing the client.
// Promoting the already-loaded GTK 2 libraries to RTLD_GLOBAL before opening
// the GTK 3 backend with RTLD_LOCAL keeps GTK/GDK calls bound to GTK 2, and
// degrades cleanly to no-ops when no backend library is installed.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define APPIND_EXPORT __attribute__((visibility("default")))

typedef void *(*fn_new)(const char *, const char *, int);
typedef void *(*fn_new_with_path)(const char *, const char *, int, const char *);
typedef void (*fn_set_status)(void *, int);
typedef void (*fn_set_menu)(void *, void *);
typedef void (*fn_set_str)(void *, const char *);
typedef void (*fn_set_str2)(void *, const char *, const char *);
typedef void (*fn_set_u32)(void *, uint32_t);
typedef void (*fn_set_ptr)(void *, void *);

static struct {
    fn_new new_;
    fn_new_with_path new_with_path;
    fn_set_status set_status;
    fn_set_menu set_menu;
    fn_set_str set_title;
    fn_set_str set_icon;
    fn_set_str2 set_icon_full;
    fn_set_str set_attention_icon;
    fn_set_str2 set_attention_icon_full;
    fn_set_str set_icon_theme_path;
    fn_set_str2 set_label;
    fn_set_u32 set_ordering_index;
    fn_set_ptr set_secondary_activate_target;
} api;

static pthread_once_t init_once = PTHREAD_ONCE_INIT;

#define RESOLVE(field, symname)                                            \
    do {                                                                   \
        _Static_assert(sizeof(api.field) == sizeof(void *), "fn ptr ABI"); \
        void *sym_ = dlsym(handle, symname);                               \
        memcpy(&api.field, &sym_, sizeof(api.field));                      \
    } while (0)

static void init_backend(void)
{
    static const char *const gtk2_libs[] = {
        "libgtk-x11-2.0.so.0",
        "libgdk-x11-2.0.so.0",
    };
    for (size_t i = 0; i < sizeof(gtk2_libs) / sizeof(gtk2_libs[0]); i++)
        (void)dlopen(gtk2_libs[i], RTLD_NOLOAD | RTLD_NOW | RTLD_GLOBAL);

    static const char *const backends[] = {
        "libayatana-appindicator3.so.1",
        "libappindicator3.so.1",
    };
    void *handle = NULL;
    for (size_t i = 0; i < sizeof(backends) / sizeof(backends[0]); i++) {
        handle = dlopen(backends[i], RTLD_LAZY | RTLD_LOCAL);
        if (handle)
            break;
    }

    if (handle) {
        RESOLVE(new_, "app_indicator_new");
        RESOLVE(new_with_path, "app_indicator_new_with_path");
        RESOLVE(set_status, "app_indicator_set_status");
        RESOLVE(set_menu, "app_indicator_set_menu");
        RESOLVE(set_title, "app_indicator_set_title");
        RESOLVE(set_icon, "app_indicator_set_icon");
        RESOLVE(set_icon_full, "app_indicator_set_icon_full");
        RESOLVE(set_attention_icon, "app_indicator_set_attention_icon");
        RESOLVE(set_attention_icon_full, "app_indicator_set_attention_icon_full");
        RESOLVE(set_icon_theme_path, "app_indicator_set_icon_theme_path");
        RESOLVE(set_label, "app_indicator_set_label");
        RESOLVE(set_ordering_index, "app_indicator_set_ordering_index");
        RESOLVE(set_secondary_activate_target, "app_indicator_set_secondary_activate_target");
    }

    (void)dlerror();
}

static void ensure_init(void)
{
    (void)pthread_once(&init_once, init_backend);
}

APPIND_EXPORT void *app_indicator_new(const char *id, const char *icon_name, int category)
{
    ensure_init();
    if (!api.new_)
        return NULL;
    return api.new_(id, icon_name, category);
}

APPIND_EXPORT void *app_indicator_new_with_path(const char *id, const char *icon_name, int category,
                                                const char *icon_theme_path)
{
    ensure_init();
    if (!api.new_with_path)
        return NULL;
    return api.new_with_path(id, icon_name, category, icon_theme_path);
}

APPIND_EXPORT void app_indicator_set_status(void *self, int status)
{
    if (!self)
        return;
    ensure_init();
    if (api.set_status)
        api.set_status(self, status);
}

APPIND_EXPORT void app_indicator_set_menu(void *self, void *menu)
{
    if (!self)
        return;
    ensure_init();
    if (api.set_menu)
        api.set_menu(self, menu);
}

APPIND_EXPORT void app_indicator_set_title(void *self, const char *title)
{
    if (!self)
        return;
    ensure_init();
    if (api.set_title)
        api.set_title(self, title);
}

APPIND_EXPORT void app_indicator_set_icon(void *self, const char *icon_name)
{
    if (!self)
        return;
    ensure_init();
    if (api.set_icon)
        api.set_icon(self, icon_name);
}

APPIND_EXPORT void app_indicator_set_icon_full(void *self, const char *icon_name,
                                               const char *icon_desc)
{
    if (!self)
        return;
    ensure_init();
    if (api.set_icon_full)
        api.set_icon_full(self, icon_name, icon_desc);
}

APPIND_EXPORT void app_indicator_set_attention_icon(void *self, const char *icon_name)
{
    if (!self)
        return;
    ensure_init();
    if (api.set_attention_icon)
        api.set_attention_icon(self, icon_name);
}

APPIND_EXPORT void app_indicator_set_attention_icon_full(void *self, const char *icon_name,
                                                         const char *icon_desc)
{
    if (!self)
        return;
    ensure_init();
    if (api.set_attention_icon_full)
        api.set_attention_icon_full(self, icon_name, icon_desc);
}

APPIND_EXPORT void app_indicator_set_icon_theme_path(void *self, const char *icon_theme_path)
{
    if (!self)
        return;
    ensure_init();
    if (api.set_icon_theme_path)
        api.set_icon_theme_path(self, icon_theme_path);
}

APPIND_EXPORT void app_indicator_set_label(void *self, const char *label, const char *guide)
{
    if (!self)
        return;
    ensure_init();
    if (api.set_label)
        api.set_label(self, label, guide);
}

APPIND_EXPORT void app_indicator_set_ordering_index(void *self, uint32_t ordering_index)
{
    if (!self)
        return;
    ensure_init();
    if (api.set_ordering_index)
        api.set_ordering_index(self, ordering_index);
}

APPIND_EXPORT void app_indicator_set_secondary_activate_target(void *self, void *menuitem)
{
    if (!self)
        return;
    ensure_init();
    if (api.set_secondary_activate_target)
        api.set_secondary_activate_target(self, menuitem);
}
