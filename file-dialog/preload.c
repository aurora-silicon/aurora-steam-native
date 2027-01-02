// SPDX-License-Identifier: MIT
// Valve's ARM64 Linux Steam client compiles only CFallbackFileOpenDialog, which
// delegates to VGUI_Surface040::OpenFileDialog (vtable slot 175). In
// steamrtarm64/vgui2_s.so that slot points to a stub returning false.
// Route that stub to the host XDG Desktop Portal FileChooser over session D-Bus
// without touching non-stub implementations or leaking into child processes.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define VGUI_SURFACE_INTERFACE "VGUI_Surface040"
#define VGUI_SURFACE_OPEN_FILE_DIALOG_SLOT 175

#define PORTAL_BUS_NAME "org.freedesktop.portal.Desktop"
#define PORTAL_OBJECT_PATH "/org/freedesktop/portal/desktop"
#define PORTAL_FILE_CHOOSER_IFACE "org.freedesktop.portal.FileChooser"
#define PORTAL_REQUEST_IFACE "org.freedesktop.portal.Request"
#define DBUS_BUS_NAME "org.freedesktop.DBus"
#define DBUS_OBJECT_PATH "/org/freedesktop/DBus"
#define DBUS_IFACE "org.freedesktop.DBus"

#define G_BUS_TYPE_SESSION 2
#define G_DBUS_CALL_FLAGS_NONE 0
#define G_DBUS_SIGNAL_FLAGS_NONE 0
#define PORTAL_CALL_TIMEOUT_MS 30000

typedef int gboolean;
typedef char gchar;
typedef int gint;
typedef unsigned int guint;
typedef uint32_t guint32;
typedef size_t gsize;
typedef ssize_t gssize;
typedef void *gpointer;
typedef void (*GDestroyNotify)(gpointer data);

typedef struct _GError GError;
typedef struct _GCancellable GCancellable;
typedef struct _GDBusConnection GDBusConnection;
typedef struct _GMainContext GMainContext;
typedef struct _GMainLoop GMainLoop;
typedef struct _GVariant GVariant;
typedef struct _GVariantBuilder GVariantBuilder;
typedef struct _GVariantType GVariantType;

typedef void (*GDBusSignalCallback)(GDBusConnection *connection,
                                    const gchar *sender_name,
                                    const gchar *object_path,
                                    const gchar *interface_name,
                                    const gchar *signal_name,
                                    GVariant *parameters,
                                    gpointer user_data);

struct gio_api {
    GDBusConnection *(*g_bus_get_sync)(int bus_type, GCancellable *cancellable, GError **error);
    const gchar *(*g_dbus_connection_get_unique_name)(GDBusConnection *connection);
    guint (*g_dbus_connection_signal_subscribe)(GDBusConnection *connection,
                                                const gchar *sender,
                                                const gchar *interface_name,
                                                const gchar *member,
                                                const gchar *object_path,
                                                const gchar *arg0,
                                                int flags,
                                                GDBusSignalCallback callback,
                                                gpointer user_data,
                                                GDestroyNotify user_data_free_func);
    void (*g_dbus_connection_signal_unsubscribe)(GDBusConnection *connection, guint subscription_id);
    GVariant *(*g_dbus_connection_call_sync)(GDBusConnection *connection,
                                             const gchar *bus_name,
                                             const gchar *object_path,
                                             const gchar *interface_name,
                                             const gchar *method_name,
                                             GVariant *parameters,
                                             const GVariantType *reply_type,
                                             int flags,
                                             gint timeout_msec,
                                             GCancellable *cancellable,
                                             GError **error);
    void (*g_object_unref)(gpointer object);

    GMainContext *(*g_main_context_new)(void);
    void (*g_main_context_unref)(GMainContext *context);
    void (*g_main_context_push_thread_default)(GMainContext *context);
    void (*g_main_context_pop_thread_default)(GMainContext *context);
    GMainLoop *(*g_main_loop_new)(GMainContext *context, gboolean is_running);
    void (*g_main_loop_run)(GMainLoop *loop);
    void (*g_main_loop_quit)(GMainLoop *loop);
    void (*g_main_loop_unref)(GMainLoop *loop);

    GVariantBuilder *(*g_variant_builder_new)(const GVariantType *type);
    void (*g_variant_builder_unref)(GVariantBuilder *builder);
    void (*g_variant_builder_add)(GVariantBuilder *builder, const gchar *format_string, ...);
    void (*g_variant_builder_add_value)(GVariantBuilder *builder, GVariant *value);
    GVariant *(*g_variant_builder_end)(GVariantBuilder *builder);
    GVariant *(*g_variant_new)(const gchar *format_string, ...);
    GVariant *(*g_variant_new_string)(const gchar *string);
    GVariant *(*g_variant_new_boolean)(gboolean value);
    GVariant *(*g_variant_new_bytestring)(const gchar *string);
    GVariant *(*g_variant_get_child_value)(GVariant *value, gsize index_);
    gsize (*g_variant_n_children)(GVariant *value);
    const gchar *(*g_variant_get_string)(GVariant *value, gsize *length);
    guint32 (*g_variant_get_uint32)(GVariant *value);
    GVariant *(*g_variant_lookup_value)(GVariant *dictionary,
                                        const gchar *key,
                                        const GVariantType *expected_type);
    void (*g_variant_unref)(GVariant *value);

    gchar *(*g_filename_from_uri)(const gchar *uri, gchar **hostname, GError **error);
    gboolean (*g_utf8_validate)(const gchar *str, gssize max_len, const gchar **end);
    void (*g_error_free)(GError *error);
    void (*g_free)(gpointer mem);
};

typedef void *(*dlsym_fn)(void *, const char *);
typedef void *(*create_interface_fn)(const char *, int *);

static _Atomic(dlsym_fn) real_dlsym_ptr;
static _Atomic(create_interface_fn) real_vgui_create_interface;
static atomic_bool is_steam_client;
static atomic_uint_fast64_t request_counter;

static pthread_mutex_t patch_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t gio_lock = PTHREAD_MUTEX_INITIALIZER;
static bool gio_init_done;
static bool gio_ready;
static struct gio_api gio;

static bool has_basename(const char *path, const char *want)
{
    if (!path || !want)
        return false;
    const char *base = strrchr(path, '/');
    return strcmp(base ? base + 1 : path, want) == 0;
}

__attribute__((visibility("hidden"), used))
dlsym_fn aurora_get_real_dlsym(void)
{
    dlsym_fn fn = atomic_load_explicit(&real_dlsym_ptr, memory_order_acquire);
    if (fn)
        return fn;
#if defined(__aarch64__)
    fn = (dlsym_fn)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.17");
#elif defined(__x86_64__)
    fn = (dlsym_fn)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
#endif
    if (!fn)
        fn = (dlsym_fn)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
    if (fn)
        atomic_store_explicit(&real_dlsym_ptr, fn, memory_order_release);
    return fn;
}

static bool load_gio(void)
{
    pthread_mutex_lock(&gio_lock);
    if (gio_init_done) {
        bool ok = gio_ready;
        pthread_mutex_unlock(&gio_lock);
        return ok;
    }
    gio_init_done = true;

    dlsym_fn fn = aurora_get_real_dlsym();
    if (!fn) {
        pthread_mutex_unlock(&gio_lock);
        return false;
    }

    void *lib = dlopen("libgio-2.0.so.0", RTLD_LAZY | RTLD_NOLOAD);
    if (!lib)
        lib = dlopen("libgio-2.0.so.0", RTLD_LAZY);
    if (!lib) {
        pthread_mutex_unlock(&gio_lock);
        return false;
    }

#define LOAD_SYM(field)                                  \
    do {                                                 \
        *(void **)(&gio.field) = fn(lib, #field);        \
        if (!gio.field) {                                \
            pthread_mutex_unlock(&gio_lock);             \
            return false;                                \
        }                                                \
    } while (0)

    LOAD_SYM(g_bus_get_sync);
    LOAD_SYM(g_dbus_connection_get_unique_name);
    LOAD_SYM(g_dbus_connection_signal_subscribe);
    LOAD_SYM(g_dbus_connection_signal_unsubscribe);
    LOAD_SYM(g_dbus_connection_call_sync);
    LOAD_SYM(g_object_unref);

    LOAD_SYM(g_main_context_new);
    LOAD_SYM(g_main_context_unref);
    LOAD_SYM(g_main_context_push_thread_default);
    LOAD_SYM(g_main_context_pop_thread_default);
    LOAD_SYM(g_main_loop_new);
    LOAD_SYM(g_main_loop_run);
    LOAD_SYM(g_main_loop_quit);
    LOAD_SYM(g_main_loop_unref);

    LOAD_SYM(g_variant_builder_new);
    LOAD_SYM(g_variant_builder_unref);
    LOAD_SYM(g_variant_builder_add);
    LOAD_SYM(g_variant_builder_add_value);
    LOAD_SYM(g_variant_builder_end);
    LOAD_SYM(g_variant_new);
    LOAD_SYM(g_variant_new_string);
    LOAD_SYM(g_variant_new_boolean);
    LOAD_SYM(g_variant_new_bytestring);
    LOAD_SYM(g_variant_get_child_value);
    LOAD_SYM(g_variant_n_children);
    LOAD_SYM(g_variant_get_string);
    LOAD_SYM(g_variant_get_uint32);
    LOAD_SYM(g_variant_lookup_value);
    LOAD_SYM(g_variant_unref);

    LOAD_SYM(g_filename_from_uri);
    LOAD_SYM(g_utf8_validate);
    LOAD_SYM(g_error_free);
    LOAD_SYM(g_free);

#undef LOAD_SYM

    gio_ready = true;
    pthread_mutex_unlock(&gio_lock);
    return true;
}

struct portal_dialog_state {
    GMainLoop *loop;
    char *out_path;
    int out_size;
    bool ok;
    bool done;
};

static void on_portal_response(GDBusConnection *connection,
                               const gchar *sender_name,
                               const gchar *object_path,
                               const gchar *interface_name,
                               const gchar *signal_name,
                               GVariant *parameters,
                               gpointer user_data)
{
    (void)connection;
    (void)sender_name;
    (void)object_path;
    (void)interface_name;
    (void)signal_name;

    struct portal_dialog_state *state = user_data;
    if (state->done)
        return;

    if (parameters && gio.g_variant_n_children(parameters) >= 2) {
        GVariant *resp_var = gio.g_variant_get_child_value(parameters, 0);
        GVariant *results = gio.g_variant_get_child_value(parameters, 1);
        guint32 response = resp_var ? gio.g_variant_get_uint32(resp_var) : 1;

        if (response == 0 && results) {
            GVariant *uris = gio.g_variant_lookup_value(
                results, "uris", (const GVariantType *)"as");
            if (uris && gio.g_variant_n_children(uris) > 0) {
                GVariant *uri_var = gio.g_variant_get_child_value(uris, 0);
                const gchar *uri = uri_var ? gio.g_variant_get_string(uri_var, NULL) : NULL;
                if (uri) {
                    GError *err = NULL;
                    gchar *path = gio.g_filename_from_uri(uri, NULL, &err);
                    if (path) {
                        size_t len = strlen(path);
                        if (len + 1 <= (size_t)state->out_size) {
                            memcpy(state->out_path, path, len + 1);
                            state->ok = true;
                        }
                        gio.g_free(path);
                    }
                    if (err)
                        gio.g_error_free(err);
                }
                if (uri_var)
                    gio.g_variant_unref(uri_var);
            }
            if (uris)
                gio.g_variant_unref(uris);
        }

        if (resp_var)
            gio.g_variant_unref(resp_var);
        if (results)
            gio.g_variant_unref(results);
    }

    state->done = true;
    gio.g_main_loop_quit(state->loop);
}

static void on_portal_owner_changed(GDBusConnection *connection,
                                    const gchar *sender_name,
                                    const gchar *object_path,
                                    const gchar *interface_name,
                                    const gchar *signal_name,
                                    GVariant *parameters,
                                    gpointer user_data)
{
    (void)connection;
    (void)sender_name;
    (void)object_path;
    (void)interface_name;
    (void)signal_name;

    struct portal_dialog_state *state = user_data;
    if (state->done || !parameters || gio.g_variant_n_children(parameters) < 3)
        return;

    GVariant *new_owner_var = gio.g_variant_get_child_value(parameters, 2);
    const gchar *new_owner = new_owner_var ? gio.g_variant_get_string(new_owner_var, NULL) : NULL;
    if (!new_owner || !*new_owner) {
        state->done = true;
        gio.g_main_loop_quit(state->loop);
    }
    if (new_owner_var)
        gio.g_variant_unref(new_owner_var);
}

static GVariant *build_portal_filters(const char *filters)
{
    if (!filters || !*filters)
        return NULL;

    GVariantBuilder *outer = gio.g_variant_builder_new((const GVariantType *)"a(sa(us))");
    if (!outer)
        return NULL;

    size_t filter_count = 0;
    const char *p = filters;
    while (*p) {
        const char *desc = p;
        p += strlen(desc) + 1;
        if (!*p)
            break;
        const char *patterns = p;
        p += strlen(patterns) + 1;

        GVariantBuilder *inner = gio.g_variant_builder_new((const GVariantType *)"a(us)");
        if (!inner)
            break;

        size_t pat_count = 0;
        const char *q = patterns;
        while (*q) {
            const char *semi = strchr(q, ';');
            const char *end = semi ? semi : q + strlen(q);
            while (q < end && (*q == ' ' || *q == '\t'))
                q++;
            while (end > q && (end[-1] == ' ' || end[-1] == '\t'))
                end--;

            if (end > q) {
                size_t tok_len = (size_t)(end - q);
                if (tok_len < 65536) {
                    char stack_buf[256];
                    char *buf = stack_buf;
                    bool heap = false;
                    if (tok_len >= sizeof(stack_buf)) {
                        buf = malloc(tok_len + 1);
                        heap = true;
                    }
                    if (buf) {
                        memcpy(buf, q, tok_len);
                        buf[tok_len] = '\0';
                        const char *glob = strcmp(buf, "*.*") == 0 ? "*" : buf;
                        if (gio.g_utf8_validate(glob, -1, NULL)) {
                            gio.g_variant_builder_add(inner, "(us)", (guint32)0, glob);
                            pat_count++;
                        }
                        if (heap)
                            free(buf);
                    }
                }
            }
            if (!semi)
                break;
            q = semi + 1;
        }

        if (pat_count > 0) {
            const char *label = gio.g_utf8_validate(desc, -1, NULL) ? desc : "Files";
            GVariant *pat_array = gio.g_variant_builder_end(inner);
            GVariant *entry = gio.g_variant_new("(s@a(us))", label, pat_array);
            gio.g_variant_builder_add_value(outer, entry);
            filter_count++;
        }
        gio.g_variant_builder_unref(inner);
    }

    GVariant *result = filter_count > 0 ? gio.g_variant_builder_end(outer) : NULL;
    gio.g_variant_builder_unref(outer);
    return result;
}

static void add_initial_file_options(GVariantBuilder *opts,
                                     const char *initial_file,
                                     bool save_mode)
{
    if (!initial_file || !*initial_file)
        return;

    size_t len = strlen(initial_file);
    struct stat st;
    bool is_dir = (initial_file[len - 1] == '/') ||
                  (stat(initial_file, &st) == 0 && S_ISDIR(st.st_mode));
    if (is_dir) {
        gio.g_variant_builder_add(opts, "{sv}", "current_folder",
                                  gio.g_variant_new_bytestring(initial_file));
        return;
    }

    const char *slash = strrchr(initial_file, '/');
    if (slash) {
        if (slash == initial_file) {
            gio.g_variant_builder_add(opts, "{sv}", "current_folder",
                                      gio.g_variant_new_bytestring("/"));
        } else {
            size_t dir_len = (size_t)(slash - initial_file);
            char *dir = malloc(dir_len + 1);
            if (dir) {
                memcpy(dir, initial_file, dir_len);
                dir[dir_len] = '\0';
                gio.g_variant_builder_add(opts, "{sv}", "current_folder",
                                          gio.g_variant_new_bytestring(dir));
                free(dir);
            }
        }
        const char *base = slash + 1;
        if (save_mode && *base && gio.g_utf8_validate(base, -1, NULL)) {
            gio.g_variant_builder_add(opts, "{sv}", "current_name",
                                      gio.g_variant_new_string(base));
        }
    } else if (save_mode && gio.g_utf8_validate(initial_file, -1, NULL)) {
        gio.g_variant_builder_add(opts, "{sv}", "current_name",
                                  gio.g_variant_new_string(initial_file));
    }
}

static bool aurora_open_file_dialog(void *self,
                                    const char *title,
                                    const char *initial_file,
                                    const char *filters,
                                    char *out_path,
                                    int out_size,
                                    bool save_mode)
{
    (void)self;

    if (!out_path || out_size <= 1)
        return false;
    if (!load_gio())
        return false;

    GMainContext *ctx = gio.g_main_context_new();
    if (!ctx)
        return false;
    gio.g_main_context_push_thread_default(ctx);

    GMainLoop *loop = gio.g_main_loop_new(ctx, 0);
    GDBusConnection *conn = NULL;
    guint sub_id = 0;
    guint owner_sub_id = 0;

    struct portal_dialog_state state = {
        .loop = loop,
        .out_path = out_path,
        .out_size = out_size,
        .ok = false,
        .done = false,
    };

    if (!loop)
        goto cleanup;

    GError *err = NULL;
    conn = gio.g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
    if (!conn) {
        if (err)
            gio.g_error_free(err);
        goto cleanup;
    }

    uint64_t seq = atomic_fetch_add_explicit(&request_counter, 1, memory_order_relaxed) + 1;
    char token[96];
    snprintf(token, sizeof(token), "aurora_steam_%ld_%llu",
             (long)getpid(), (unsigned long long)seq);

    char predicted_path[256] = {0};
    const gchar *unique_name = gio.g_dbus_connection_get_unique_name(conn);
    if (unique_name && unique_name[0] == ':') {
        char sender[128];
        size_t j = 0;
        for (size_t i = 1; unique_name[i] && j + 1 < sizeof(sender); i++)
            sender[j++] = (unique_name[i] == '.') ? '_' : unique_name[i];
        sender[j] = '\0';

        int n = snprintf(predicted_path, sizeof(predicted_path),
                         "/org/freedesktop/portal/desktop/request/%s/%s",
                         sender, token);
        if (n > 0 && (size_t)n < sizeof(predicted_path)) {
            sub_id = gio.g_dbus_connection_signal_subscribe(
                conn,
                PORTAL_BUS_NAME,
                PORTAL_REQUEST_IFACE,
                "Response",
                predicted_path,
                NULL,
                G_DBUS_SIGNAL_FLAGS_NONE,
                on_portal_response,
                &state,
                NULL);
        }
    }

    owner_sub_id = gio.g_dbus_connection_signal_subscribe(
        conn,
        DBUS_BUS_NAME,
        DBUS_IFACE,
        "NameOwnerChanged",
        DBUS_OBJECT_PATH,
        PORTAL_BUS_NAME,
        G_DBUS_SIGNAL_FLAGS_NONE,
        on_portal_owner_changed,
        &state,
        NULL);

    GVariantBuilder *opts = gio.g_variant_builder_new((const GVariantType *)"a{sv}");
    if (!opts)
        goto cleanup;

    gio.g_variant_builder_add(opts, "{sv}", "handle_token", gio.g_variant_new_string(token));
    gio.g_variant_builder_add(opts, "{sv}", "modal", gio.g_variant_new_boolean(1));

    bool directory_mode = !save_mode && (!filters || filters[0] == '\0');
    if (directory_mode) {
        gio.g_variant_builder_add(opts, "{sv}", "directory", gio.g_variant_new_boolean(1));
    } else if (filters && filters[0] != '\0') {
        GVariant *filter_var = build_portal_filters(filters);
        if (filter_var)
            gio.g_variant_builder_add(opts, "{sv}", "filters", filter_var);
    }

    add_initial_file_options(opts, initial_file, save_mode);

    GVariant *opts_var = gio.g_variant_builder_end(opts);
    gio.g_variant_builder_unref(opts);

    const char *safe_title = (title && gio.g_utf8_validate(title, -1, NULL)) ? title : "";
    GVariant *params = gio.g_variant_new("(ss@a{sv})", "", safe_title, opts_var);

    GVariant *reply = gio.g_dbus_connection_call_sync(
        conn,
        PORTAL_BUS_NAME,
        PORTAL_OBJECT_PATH,
        PORTAL_FILE_CHOOSER_IFACE,
        save_mode ? "SaveFile" : "OpenFile",
        params,
        (const GVariantType *)"(o)",
        G_DBUS_CALL_FLAGS_NONE,
        PORTAL_CALL_TIMEOUT_MS,
        NULL,
        &err);
    if (!reply) {
        if (err)
            gio.g_error_free(err);
        goto cleanup;
    }

    GVariant *path_var = gio.g_variant_get_child_value(reply, 0);
    const gchar *actual_path = path_var ? gio.g_variant_get_string(path_var, NULL) : NULL;
    if (actual_path && *actual_path) {
        if (!sub_id || strcmp(actual_path, predicted_path) != 0) {
            if (sub_id) {
                gio.g_dbus_connection_signal_unsubscribe(conn, sub_id);
                sub_id = 0;
            }
            sub_id = gio.g_dbus_connection_signal_subscribe(
                conn,
                PORTAL_BUS_NAME,
                PORTAL_REQUEST_IFACE,
                "Response",
                actual_path,
                NULL,
                G_DBUS_SIGNAL_FLAGS_NONE,
                on_portal_response,
                &state,
                NULL);
        }
    } else {
        if (path_var)
            gio.g_variant_unref(path_var);
        gio.g_variant_unref(reply);
        goto cleanup;
    }

    gio.g_variant_unref(path_var);
    gio.g_variant_unref(reply);

    if (sub_id && !state.done)
        gio.g_main_loop_run(loop);

cleanup:
    if (conn) {
        if (sub_id)
            gio.g_dbus_connection_signal_unsubscribe(conn, sub_id);
        if (owner_sub_id)
            gio.g_dbus_connection_signal_unsubscribe(conn, owner_sub_id);
        gio.g_object_unref(conn);
    }
    if (loop)
        gio.g_main_loop_unref(loop);
    gio.g_main_context_pop_thread_default(ctx);
    gio.g_main_context_unref(ctx);
    return state.ok;
}

static bool is_return_false_stub(const void *fn)
{
#if defined(__aarch64__)
    uint32_t insns[2];
    memcpy(insns, fn, sizeof(insns));
    /* mov w0, #0; ret */
    return insns[0] == 0x52800000u && insns[1] == 0xd65f03c0u;
#elif defined(__x86_64__)
    const uint8_t *p = fn;
    uint8_t head[4];
    memcpy(head, p, 3);
    /* xor eax, eax; ret */
    if (head[0] == 0x31 && head[1] == 0xc0 && head[2] == 0xc3)
        return true;

    /* Optional endbr64 prefix on CET-enabled builds. */
    memcpy(head, p, 4);
    if (head[0] == 0xf3 && head[1] == 0x0f && head[2] == 0x1e && head[3] == 0xfa) {
        p += 4;
        memcpy(head, p, 3);
        if (head[0] == 0x31 && head[1] == 0xc0 && head[2] == 0xc3)
            return true;
    }

    /* mov eax, 0; ret */
    uint8_t mov0[6];
    memcpy(mov0, p, sizeof(mov0));
    return mov0[0] == 0xb8 && mov0[1] == 0x00 && mov0[2] == 0x00 &&
           mov0[3] == 0x00 && mov0[4] == 0x00 && mov0[5] == 0xc3;
#else
    (void)fn;
    return false;
#endif
}

static int get_page_prot(uintptr_t addr)
{
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f)
        return -1;

    int prot = -1;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        unsigned long long start = 0, end = 0;
        char perms[8] = {0};
        if (sscanf(line, "%llx-%llx %7s", &start, &end, perms) == 3) {
            if ((uintptr_t)start <= addr && addr < (uintptr_t)end) {
                prot = 0;
                if (perms[0] == 'r')
                    prot |= PROT_READ;
                if (perms[1] == 'w')
                    prot |= PROT_WRITE;
                if (perms[2] == 'x')
                    prot |= PROT_EXEC;
                break;
            }
        }
    }
    fclose(f);
    return prot;
}

static void maybe_patch_surface_vtable(void *iface)
{
    pthread_mutex_lock(&patch_lock);

    void **vt = *(void ***)iface;
    if (!vt)
        goto out;

    void *slot = vt[VGUI_SURFACE_OPEN_FILE_DIALOG_SLOT];
    if (!slot || slot == (void *)aurora_open_file_dialog)
        goto out;

    Dl_info slot_info;
    if (!dladdr(slot, &slot_info) || !has_basename(slot_info.dli_fname, "vgui2_s.so"))
        goto out;

    if (!is_return_false_stub(slot))
        goto out;

    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0)
        goto out;

    uintptr_t slot_addr = (uintptr_t)&vt[VGUI_SURFACE_OPEN_FILE_DIALOG_SLOT];
    uintptr_t page_start = slot_addr & ~(uintptr_t)(page_size - 1);
    int orig_prot = get_page_prot(slot_addr);
    if (orig_prot < 0)
        goto out;

    bool changed_prot = false;
    if (!(orig_prot & PROT_WRITE)) {
        if (mprotect((void *)page_start, (size_t)page_size,
                     orig_prot | PROT_READ | PROT_WRITE) != 0)
            goto out;
        changed_prot = true;
    }

    __atomic_store_n(&vt[VGUI_SURFACE_OPEN_FILE_DIALOG_SLOT],
                     (void *)aurora_open_file_dialog, __ATOMIC_RELEASE);

    if (changed_prot)
        (void)mprotect((void *)page_start, (size_t)page_size, orig_prot);

out:
    pthread_mutex_unlock(&patch_lock);
}

static void *aurora_vgui_create_interface(const char *name, int *return_code)
{
    create_interface_fn fn = atomic_load_explicit(&real_vgui_create_interface, memory_order_acquire);
    if (!fn) {
        if (return_code)
            *return_code = 1;
        return NULL;
    }
    void *iface = fn(name, return_code);
    if (iface && name && strcmp(name, VGUI_SURFACE_INTERFACE) == 0)
        maybe_patch_surface_vtable(iface);
    return iface;
}

__attribute__((visibility("hidden"), used))
void *aurora_dlsym_impl(void *handle, const char *symbol)
{
    dlsym_fn fn = aurora_get_real_dlsym();
    if (!fn)
        return NULL;
    void *res = fn(handle, symbol);
    if (res && atomic_load_explicit(&is_steam_client, memory_order_acquire) &&
        symbol && strcmp(symbol, "CreateInterface") == 0) {
        Dl_info info;
        if (dladdr(res, &info) && has_basename(info.dli_fname, "vgui2_s.so")) {
            atomic_store_explicit(&real_vgui_create_interface,
                                  (create_interface_fn)res,
                                  memory_order_release);
            return (void *)aurora_vgui_create_interface;
        }
    }
    return res;
}

// Forward RTLD_NEXT calls via a tail jump so glibc's dlsym sees the original
// caller's return address (essential when another preload such as
// steam-shader-cache.so follows this library in LD_PRELOAD).
#if defined(__aarch64__)
__asm__(
    ".pushsection .text\n"
    ".globl dlsym\n"
    ".type dlsym, %function\n"
    "dlsym:\n"
    ".cfi_startproc\n"
    "hint #34\n"
    "cmn x0, #1\n"
    "b.ne aurora_dlsym_impl\n"
    "stp x29, x30, [sp, #-32]!\n"
    ".cfi_def_cfa_offset 32\n"
    ".cfi_offset x29, -32\n"
    ".cfi_offset x30, -24\n"
    "mov x29, sp\n"
    "stp x0, x1, [sp, #16]\n"
    "bl aurora_get_real_dlsym\n"
    "mov x16, x0\n"
    "ldp x0, x1, [sp, #16]\n"
    "ldp x29, x30, [sp], #32\n"
    ".cfi_restore x30\n"
    ".cfi_restore x29\n"
    ".cfi_def_cfa_offset 0\n"
    "cbz x16, 1f\n"
    "br x16\n"
    "1:\n"
    "ret\n"
    ".cfi_endproc\n"
    ".size dlsym, .-dlsym\n"
    ".popsection\n"
);
#elif defined(__x86_64__)
__asm__(
    ".pushsection .text\n"
    ".globl dlsym\n"
    ".type dlsym, @function\n"
    "dlsym:\n"
    ".cfi_startproc\n"
#ifdef __CET__
    "endbr64\n"
#endif
    "cmpq $-1, %rdi\n"
    "jne aurora_dlsym_impl\n"
    "pushq %rdi\n"
    ".cfi_adjust_cfa_offset 8\n"
    "pushq %rsi\n"
    ".cfi_adjust_cfa_offset 8\n"
    "subq $8, %rsp\n"
    ".cfi_adjust_cfa_offset 8\n"
    "call aurora_get_real_dlsym\n"
    "addq $8, %rsp\n"
    ".cfi_adjust_cfa_offset -8\n"
    "popq %rsi\n"
    ".cfi_adjust_cfa_offset -8\n"
    "popq %rdi\n"
    ".cfi_adjust_cfa_offset -8\n"
    "testq %rax, %rax\n"
    "jz 1f\n"
    "jmp *%rax\n"
    "1:\n"
    "ret\n"
    ".cfi_endproc\n"
    ".size dlsym, .-dlsym\n"
    ".popsection\n"
);
#else
void *dlsym(void *handle, const char *symbol)
{
    return aurora_dlsym_impl(handle, symbol);
}
#endif

static void strip_self_from_preload(void)
{
    Dl_info self;
    const char *preload = getenv("LD_PRELOAD");
    if (!preload || !*preload ||
        !dladdr((void *)strip_self_from_preload, &self) || !self.dli_fname)
        return;

    size_t self_len = strlen(self.dli_fname);
    size_t len = strlen(preload);
    char *out = malloc(len + 1);
    if (!out)
        return;

    bool removed = false;
    size_t out_len = 0;
    const char *p = preload;
    while (*p) {
        const char *sep = strchr(p, ':');
        size_t tok_len = sep ? (size_t)(sep - p) : strlen(p);
        if (tok_len == self_len && memcmp(p, self.dli_fname, self_len) == 0) {
            removed = true;
        } else if (tok_len > 0) {
            if (out_len > 0)
                out[out_len++] = ':';
            memcpy(out + out_len, p, tok_len);
            out_len += tok_len;
        }
        if (!sep)
            break;
        p = sep + 1;
    }
    out[out_len] = '\0';

    if (removed) {
        if (out_len > 0)
            setenv("LD_PRELOAD", out, 1);
        else
            unsetenv("LD_PRELOAD");
    }
    free(out);
}

__attribute__((constructor)) static void init(void)
{
    (void)aurora_get_real_dlsym();
    strip_self_from_preload();

    const char suffix[] = "/steamrtarm64/steam";
    char path[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", path, sizeof(path));
    bool matched = n >= (ssize_t)(sizeof(suffix) - 1) && n < PATH_MAX &&
                   memcmp(path + n - (sizeof(suffix) - 1), suffix, sizeof(suffix) - 1) == 0;
    atomic_store_explicit(&is_steam_client, matched, memory_order_release);
}
