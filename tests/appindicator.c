// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(MOCK_GTK2)

int gtk_widget_show(void *widget)
{
    (void)widget;
    return 0x2002;
}

#elif defined(MOCK_GDK2)

unsigned long gdk_display_manager_get_type(void)
{
    return 0x2003UL;
}

#elif defined(MOCK_BACKEND)

#ifndef BACKEND_TAG
#define BACKEND_TAG 1
#endif

static FILE *log_stream(void)
{
    const char *path = getenv("MOCK_LOG");
    assert(path != NULL);
    FILE *fp = fopen(path, "a");
    assert(fp != NULL);
    return fp;
}

int mock_backend_private_sentinel(void)
{
    return BACKEND_TAG;
}

__attribute__((constructor)) static void mock_backend_init(void)
{
    const char *expect_gtk2 = getenv("MOCK_EXPECT_GTK2");
    if (expect_gtk2 && !strcmp(expect_gtk2, "1")) {
        void *gtk_sym = dlsym(RTLD_DEFAULT, "gtk_widget_show");
        void *gdk_sym = dlsym(RTLD_DEFAULT, "gdk_display_manager_get_type");
        assert(gtk_sym != NULL);
        assert(gdk_sym != NULL);
        int (*gtk_fn)(void *) = NULL;
        unsigned long (*gdk_fn)(void) = NULL;
        memcpy(&gtk_fn, &gtk_sym, sizeof(gtk_fn));
        memcpy(&gdk_fn, &gdk_sym, sizeof(gdk_fn));
        assert(gtk_fn(NULL) == 0x2002);
        assert(gdk_fn() == 0x2003UL);
    } else if (expect_gtk2 && !strcmp(expect_gtk2, "0")) {
        assert(dlsym(RTLD_DEFAULT, "gtk_widget_show") == NULL);
        assert(dlsym(RTLD_DEFAULT, "gdk_display_manager_get_type") == NULL);
    }
}

void *app_indicator_new(const char *id, const char *icon_name, int category)
{
    FILE *fp = log_stream();
    fprintf(fp, "new:%d:%s:%s:%d\n", BACKEND_TAG, id, icon_name, category);
    fclose(fp);
    return (void *)(uintptr_t)(0x20000 + BACKEND_TAG);
}

void *app_indicator_new_with_path(const char *id, const char *icon_name, int category,
                                  const char *icon_theme_path)
{
    FILE *fp = log_stream();
    fprintf(fp, "new_with_path:%d:%s:%s:%d:%s\n", BACKEND_TAG, id, icon_name, category,
            icon_theme_path);
    fclose(fp);
    return (void *)(uintptr_t)(0x10000 + BACKEND_TAG);
}

void app_indicator_set_status(void *self, int status)
{
    assert(self != NULL);
    FILE *fp = log_stream();
    fprintf(fp, "set_status:%p:%d\n", self, status);
    fclose(fp);
}

void app_indicator_set_menu(void *self, void *menu)
{
    assert(self != NULL);
    FILE *fp = log_stream();
    fprintf(fp, "set_menu:%p:%p\n", self, menu);
    fclose(fp);
}

void app_indicator_set_title(void *self, const char *title)
{
    assert(self != NULL);
    FILE *fp = log_stream();
    fprintf(fp, "set_title:%p:%s\n", self, title);
    fclose(fp);
}

void app_indicator_set_icon(void *self, const char *icon_name)
{
    assert(self != NULL);
    FILE *fp = log_stream();
    fprintf(fp, "set_icon:%p:%s\n", self, icon_name);
    fclose(fp);
}

void app_indicator_set_icon_full(void *self, const char *icon_name, const char *icon_desc)
{
    assert(self != NULL);
    FILE *fp = log_stream();
    fprintf(fp, "set_icon_full:%p:%s:%s\n", self, icon_name, icon_desc);
    fclose(fp);
}

void app_indicator_set_attention_icon(void *self, const char *icon_name)
{
    assert(self != NULL);
    FILE *fp = log_stream();
    fprintf(fp, "set_attention_icon:%p:%s\n", self, icon_name);
    fclose(fp);
}

void app_indicator_set_attention_icon_full(void *self, const char *icon_name, const char *icon_desc)
{
    assert(self != NULL);
    FILE *fp = log_stream();
    fprintf(fp, "set_attention_icon_full:%p:%s:%s\n", self, icon_name, icon_desc);
    fclose(fp);
}

void app_indicator_set_icon_theme_path(void *self, const char *icon_theme_path)
{
    assert(self != NULL);
    FILE *fp = log_stream();
    fprintf(fp, "set_icon_theme_path:%p:%s\n", self, icon_theme_path);
    fclose(fp);
}

void app_indicator_set_label(void *self, const char *label, const char *guide)
{
    assert(self != NULL);
    FILE *fp = log_stream();
    fprintf(fp, "set_label:%p:%s:%s\n", self, label, guide);
    fclose(fp);
}

void app_indicator_set_ordering_index(void *self, uint32_t ordering_index)
{
    assert(self != NULL);
    FILE *fp = log_stream();
    fprintf(fp, "set_ordering_index:%p:%u\n", self, ordering_index);
    fclose(fp);
}

void app_indicator_set_secondary_activate_target(void *self, void *menuitem)
{
    assert(self != NULL);
    FILE *fp = log_stream();
    fprintf(fp, "set_secondary_activate_target:%p:%p\n", self, menuitem);
    fclose(fp);
}

#else

typedef void *(*fn_new)(const char *, const char *, int);
typedef void *(*fn_new_with_path)(const char *, const char *, int, const char *);
typedef void (*fn_set_status)(void *, int);
typedef void (*fn_set_menu)(void *, void *);
typedef void (*fn_set_str)(void *, const char *);
typedef void (*fn_set_str2)(void *, const char *, const char *);
typedef void (*fn_set_u32)(void *, uint32_t);
typedef void (*fn_set_ptr)(void *, void *);

struct shim_api {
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
};

#define LOAD_SYM(handle, field, name)                               \
    do {                                                            \
        void *sym_ = dlsym((handle), (name));                       \
        assert(sym_ != NULL);                                       \
        memcpy(&(api->field), &sym_, sizeof(api->field));           \
    } while (0)

static void load_shim(const char *shim_path, struct shim_api *api)
{
    void *h = dlopen(shim_path, RTLD_LAZY | RTLD_LOCAL);
    assert(h != NULL);
    LOAD_SYM(h, new_, "app_indicator_new");
    LOAD_SYM(h, new_with_path, "app_indicator_new_with_path");
    LOAD_SYM(h, set_status, "app_indicator_set_status");
    LOAD_SYM(h, set_menu, "app_indicator_set_menu");
    LOAD_SYM(h, set_title, "app_indicator_set_title");
    LOAD_SYM(h, set_icon, "app_indicator_set_icon");
    LOAD_SYM(h, set_icon_full, "app_indicator_set_icon_full");
    LOAD_SYM(h, set_attention_icon, "app_indicator_set_attention_icon");
    LOAD_SYM(h, set_attention_icon_full, "app_indicator_set_attention_icon_full");
    LOAD_SYM(h, set_icon_theme_path, "app_indicator_set_icon_theme_path");
    LOAD_SYM(h, set_label, "app_indicator_set_label");
    LOAD_SYM(h, set_ordering_index, "app_indicator_set_ordering_index");
    LOAD_SYM(h, set_secondary_activate_target, "app_indicator_set_secondary_activate_target");
}

struct worker_arg {
    const struct shim_api *api;
    void *expected_ind;
};

static void *worker_fn(void *arg)
{
    struct worker_arg *w = arg;
    void *ind = w->api->new_with_path("steam-thread", "steam_tray", 0, "/icons");
    assert(ind == w->expected_ind);
    w->api->set_title(ind, "SteamThread");
    return NULL;
}

static char *read_all(const char *path)
{
    FILE *fp = fopen(path, "r");
    assert(fp != NULL);
    assert(fseek(fp, 0, SEEK_END) == 0);
    long sz = ftell(fp);
    assert(sz >= 0);
    rewind(fp);
    char *buf = malloc((size_t)sz + 1);
    assert(buf != NULL);
    size_t n = fread(buf, 1, (size_t)sz, fp);
    assert(n == (size_t)sz);
    buf[sz] = '\0';
    fclose(fp);
    return buf;
}

static void exercise_null_guards(const struct shim_api *api)
{
    api->set_status(NULL, 1);
    api->set_menu(NULL, (void *)(uintptr_t)0xdead);
    api->set_title(NULL, "ignored");
    api->set_icon(NULL, "ignored");
    api->set_icon_full(NULL, "ignored", "desc");
    api->set_attention_icon(NULL, "ignored");
    api->set_attention_icon_full(NULL, "ignored", "desc");
    api->set_icon_theme_path(NULL, "/ignored");
    api->set_label(NULL, "ignored", "guide");
    api->set_ordering_index(NULL, 7);
    api->set_secondary_activate_target(NULL, (void *)(uintptr_t)0xbeef);
}

int main(int argc, char **argv)
{
    assert(argc >= 3);
    const char *mode = argv[1];
    const char *shim_path = argv[2];

    if (!strcmp(mode, "primary") || !strcmp(mode, "fallback")) {
        assert(argc == 6);
        const char *gtk2_path = argv[3];
        const char *gdk2_path = argv[4];
        const char *log_path = argv[5];
        int expected_tag = !strcmp(mode, "primary") ? 1 : 2;
        void *expected_ind = (void *)(uintptr_t)(0x10000 + expected_tag);
        void *expected_new = (void *)(uintptr_t)(0x20000 + expected_tag);

        // Load mock GTK 2 and GDK 2 in local scope, matching steamui.so.
        void *gtk2 = dlopen(gtk2_path, RTLD_NOW | RTLD_LOCAL);
        void *gdk2 = dlopen(gdk2_path, RTLD_NOW | RTLD_LOCAL);
        assert(gtk2 != NULL);
        assert(gdk2 != NULL);
        assert(dlsym(RTLD_DEFAULT, "gtk_widget_show") == NULL);
        assert(dlsym(RTLD_DEFAULT, "gdk_display_manager_get_type") == NULL);

        struct shim_api api;
        load_shim(shim_path, &api);

        // Lazy init: dlopen of the shim alone must not promote GTK 2 yet.
        assert(dlsym(RTLD_DEFAULT, "gtk_widget_show") == NULL);
        assert(dlsym(RTLD_DEFAULT, "gdk_display_manager_get_type") == NULL);

        // NULL guards must not trigger backend crashes or even call backend.
        exercise_null_guards(&api);

        void *ind = api.new_with_path("steam", "steam_tray_mono", 0, "/usr/share/icons");
        assert(ind == expected_ind);
        assert(dlerror() == NULL);

        // After first call, both GTK 2 and GDK 2 are globally visible, while the
        // backend itself stays RTLD_LOCAL.
        assert(dlsym(RTLD_DEFAULT, "gtk_widget_show") != NULL);
        assert(dlsym(RTLD_DEFAULT, "gdk_display_manager_get_type") != NULL);
        assert(dlsym(RTLD_DEFAULT, "mock_backend_private_sentinel") == NULL);

        void *ind2 = api.new_("steam2", "steam_icon", 1);
        assert(ind2 == expected_new);

        void *fake_menu = (void *)(uintptr_t)0x55aa00;
        void *fake_item = (void *)(uintptr_t)0x66bb00;
        api.set_menu(ind, fake_menu);
        api.set_status(ind, 1);
        api.set_title(ind, "Steam");
        api.set_icon(ind, "steam_tray_mono");
        api.set_icon_full(ind, "steam_tray_mono", "Steam Tray");
        api.set_attention_icon(ind, "steam_alert");
        api.set_attention_icon_full(ind, "steam_alert", "Steam Alert");
        api.set_icon_theme_path(ind, "/opt/steam/icons");
        api.set_label(ind, "Online", "Status");
        api.set_ordering_index(ind, 42U);
        api.set_secondary_activate_target(ind, fake_item);

        // NULL guards after backend initialization must still not call backend.
        exercise_null_guards(&api);

        // Concurrent calls must remain thread-safe under pthread_once.
        pthread_t threads[4];
        struct worker_arg warg = { &api, expected_ind };
        for (int i = 0; i < 4; i++)
            assert(pthread_create(&threads[i], NULL, worker_fn, &warg) == 0);
        for (int i = 0; i < 4; i++)
            assert(pthread_join(threads[i], NULL) == 0);

        char *log = read_all(log_path);
        char expected_line[256];
        snprintf(expected_line, sizeof(expected_line),
                 "new_with_path:%d:steam:steam_tray_mono:0:/usr/share/icons\n", expected_tag);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line), "new:%d:steam2:steam_icon:1\n", expected_tag);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line), "set_menu:%p:%p\n", expected_ind, fake_menu);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line), "set_status:%p:1\n", expected_ind);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line), "set_title:%p:Steam\n", expected_ind);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line), "set_icon:%p:steam_tray_mono\n", expected_ind);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line),
                 "set_icon_full:%p:steam_tray_mono:Steam Tray\n", expected_ind);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line), "set_attention_icon:%p:steam_alert\n",
                 expected_ind);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line),
                 "set_attention_icon_full:%p:steam_alert:Steam Alert\n", expected_ind);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line),
                 "set_icon_theme_path:%p:/opt/steam/icons\n", expected_ind);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line), "set_label:%p:Online:Status\n", expected_ind);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line), "set_ordering_index:%p:42\n", expected_ind);
        assert(strstr(log, expected_line) != NULL);
        snprintf(expected_line, sizeof(expected_line),
                 "set_secondary_activate_target:%p:%p\n", expected_ind, fake_item);
        assert(strstr(log, expected_line) != NULL);
        free(log);
        return 0;
    }

    if (!strcmp(mode, "no_gtk2")) {
        assert(argc == 4);
        const char *log_path = argv[3];
        struct shim_api api;
        load_shim(shim_path, &api);
        void *ind = api.new_with_path("steam", "steam_tray_mono", 0, "/icons");
        assert(ind == (void *)(uintptr_t)0x10001);
        assert(dlsym(RTLD_DEFAULT, "gtk_widget_show") == NULL);
        api.set_status(ind, 1);
        char *log = read_all(log_path);
        assert(strstr(log, "new_with_path:1:steam:steam_tray_mono:0:/icons\n") != NULL);
        assert(strstr(log, "set_status:0x10001:1\n") != NULL);
        free(log);
        return 0;
    }

    if (!strcmp(mode, "missing")) {
        struct shim_api api;
        load_shim(shim_path, &api);
        assert(api.new_with_path("steam", "steam_tray_mono", 0, "/icons") == NULL);
        assert(dlerror() == NULL);
        assert(api.new_("steam", "steam_tray_mono", 0) == NULL);
        // Safe no-ops for both NULL and non-NULL indicator pointers when backend is absent.
        exercise_null_guards(&api);
        void *dummy = (void *)(uintptr_t)0x1234;
        api.set_status(dummy, 1);
        api.set_menu(dummy, (void *)(uintptr_t)0x5678);
        api.set_title(dummy, "Steam");
        api.set_icon(dummy, "steam");
        api.set_icon_full(dummy, "steam", "desc");
        api.set_attention_icon(dummy, "alert");
        api.set_attention_icon_full(dummy, "alert", "desc");
        api.set_icon_theme_path(dummy, "/icons");
        api.set_label(dummy, "label", "guide");
        api.set_ordering_index(dummy, 1U);
        api.set_secondary_activate_target(dummy, (void *)(uintptr_t)0x9abc);
        return 0;
    }

    return 2;
}

#endif
