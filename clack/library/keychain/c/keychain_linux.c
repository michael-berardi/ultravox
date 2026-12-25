extern void clack_free(void *);
/* Linux Secret Service backend via dlopen("libsecret-1.so.0").
 * Uses the exact attributes of Rust keyring 3.6.3 (target="default", service, username,
 * application="rust-keyring-client") with legacy v1 fallback search (service + username),
 * so items saved by UltraVox 0.13.10 are found unchanged. No plain-text fallback. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *data; size_t len, cap; } Text;
typedef struct { uint8_t *data; size_t len, cap, elem_size; } Vec;

/* Sentinel status codes shared with library/keychain and compat/keyring. */
enum {
    KC_OK = 0,
    KC_ERR_PARAM = -50,
    KC_ERR_NO_ACCESS = -25291,
    KC_ERR_NOT_FOUND = -25300,
    KC_ERR_PLATFORM = -1
};

/* Minimal GLib / libsecret ABI declarations (x86_64/arm64 LP64). */
typedef int gboolean;
typedef unsigned int guint;
typedef int gint;
typedef unsigned long gsize;
typedef long gssize;
typedef void *gpointer;
typedef const void *gconstpointer;

typedef struct {
    uint32_t domain;
    gint code;
    char *message;
} GError;

typedef struct _GList {
    gpointer data;
    struct _GList *next;
    struct _GList *prev;
} GList;

typedef struct _GHashTable GHashTable;
typedef struct _SecretService SecretService;
typedef struct _SecretItem SecretItem;
typedef struct _SecretValue SecretValue;

typedef enum {
    SECRET_SCHEMA_NONE = 0,
    SECRET_SCHEMA_DONT_MATCH_NAME = 1 << 1
} SecretSchemaFlags;

typedef enum {
    SECRET_SCHEMA_ATTRIBUTE_STRING = 0
} SecretSchemaAttributeType;

typedef struct {
    const char *name;
    SecretSchemaAttributeType type;
} SecretSchemaAttribute;

typedef struct {
    const char *name;
    SecretSchemaFlags flags;
    SecretSchemaAttribute attributes[32];
    gint reserved;
    gpointer reserved1, reserved2, reserved3, reserved4, reserved5, reserved6, reserved7;
} SecretSchema;

enum {
    SECRET_SERVICE_OPEN_SESSION = 1 << 1,
    SECRET_SEARCH_ALL = 1 << 1,
    SECRET_SEARCH_UNLOCK = 1 << 2,
    SECRET_SEARCH_LOAD_SECRETS = 1 << 3
};

static const SecretSchema SCHEMA_SEARCH_TARGET = {
    "org.freedesktop.Secret.Generic",
    SECRET_SCHEMA_DONT_MATCH_NAME,
    {
        {"target", SECRET_SCHEMA_ATTRIBUTE_STRING},
        {"service", SECRET_SCHEMA_ATTRIBUTE_STRING},
        {"username", SECRET_SCHEMA_ATTRIBUTE_STRING},
        {NULL, 0}
    }
};

static const SecretSchema SCHEMA_SEARCH_LEGACY = {
    "org.freedesktop.Secret.Generic",
    SECRET_SCHEMA_DONT_MATCH_NAME,
    {
        {"service", SECRET_SCHEMA_ATTRIBUTE_STRING},
        {"username", SECRET_SCHEMA_ATTRIBUTE_STRING},
        {NULL, 0}
    }
};

static const SecretSchema SCHEMA_STORE = {
    "org.freedesktop.Secret.Generic",
    SECRET_SCHEMA_DONT_MATCH_NAME,
    {
        {"target", SECRET_SCHEMA_ATTRIBUTE_STRING},
        {"service", SECRET_SCHEMA_ATTRIBUTE_STRING},
        {"username", SECRET_SCHEMA_ATTRIBUTE_STRING},
        {"application", SECRET_SCHEMA_ATTRIBUTE_STRING},
        {NULL, 0}
    }
};

typedef struct {
    bool tried, ok;
    char load_err[256];
    SecretService *(*service_get_sync)(guint flags, gpointer cancellable, GError **err);
    GList *(*service_search_sync)(SecretService *svc, const SecretSchema *schema, GHashTable *attrs, guint flags, gpointer cancellable, GError **err);
    gboolean (*service_store_sync)(SecretService *svc, const SecretSchema *schema, GHashTable *attrs, const char *collection, const char *label, SecretValue *value, gpointer cancellable, GError **err);
    SecretValue *(*item_get_secret)(SecretItem *item);
    gboolean (*item_set_secret_sync)(SecretItem *item, SecretValue *value, gpointer cancellable, GError **err);
    gboolean (*item_delete_sync)(SecretItem *item, gpointer cancellable, GError **err);
    SecretValue *(*value_new)(const char *secret, gssize length, const char *content_type);
    const char *(*value_get)(SecretValue *value, gsize *length);
    void (*value_unref)(SecretValue *value);
    GHashTable *(*hash_table_new)(guint (*hash_func)(gconstpointer), gboolean (*key_equal_func)(gconstpointer, gconstpointer));
    gboolean (*hash_table_insert)(GHashTable *ht, gpointer key, gpointer value);
    void (*hash_table_unref)(GHashTable *ht);
    guint (*str_hash)(gconstpointer v);
    gboolean (*str_equal)(gconstpointer v1, gconstpointer v2);
    void (*list_free)(GList *list);
    void (*object_unref)(gpointer obj);
    void (*error_free)(GError *err);
} LibSecret;

static LibSecret lib;
static pthread_mutex_t init_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local char last_msg[512];

static void set_err(const char *msg) {
    if (!msg) { last_msg[0] = 0; return; }
    snprintf(last_msg, sizeof last_msg, "%s", msg);
}

static bool load_libsecret(void) {
    pthread_mutex_lock(&init_lock);
    if (!lib.tried) {
        lib.tried = true;
        void *h = dlopen("libsecret-1.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!h) {
            const char *e = dlerror();
            snprintf(lib.load_err, sizeof lib.load_err, "Secret Service library libsecret-1.so.0 unavailable: %s", e ? e : "not found");
        } else {
            void *hg = dlopen("libglib-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
            void *ho = dlopen("libgobject-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
            if (!hg) hg = h;
            if (!ho) ho = h;
            #define LOAD(dst, handle, sym) (*(void **)(&(dst)) = dlsym((handle), (sym)))
            LOAD(lib.service_get_sync, h, "secret_service_get_sync");
            LOAD(lib.service_search_sync, h, "secret_service_search_sync");
            LOAD(lib.service_store_sync, h, "secret_service_store_sync");
            LOAD(lib.item_get_secret, h, "secret_item_get_secret");
            LOAD(lib.item_set_secret_sync, h, "secret_item_set_secret_sync");
            LOAD(lib.item_delete_sync, h, "secret_item_delete_sync");
            LOAD(lib.value_new, h, "secret_value_new");
            LOAD(lib.value_get, h, "secret_value_get");
            LOAD(lib.value_unref, h, "secret_value_unref");
            LOAD(lib.hash_table_new, hg, "g_hash_table_new");
            LOAD(lib.hash_table_insert, hg, "g_hash_table_insert");
            LOAD(lib.hash_table_unref, hg, "g_hash_table_unref");
            LOAD(lib.str_hash, hg, "g_str_hash");
            LOAD(lib.str_equal, hg, "g_str_equal");
            LOAD(lib.list_free, hg, "g_list_free");
            LOAD(lib.object_unref, ho, "g_object_unref");
            LOAD(lib.error_free, hg, "g_error_free");
            #undef LOAD
            if (lib.service_get_sync && lib.service_search_sync && lib.service_store_sync &&
                lib.item_get_secret && lib.item_set_secret_sync && lib.item_delete_sync &&
                lib.value_new && lib.value_get && lib.value_unref &&
                lib.hash_table_new && lib.hash_table_insert && lib.hash_table_unref &&
                lib.str_hash && lib.str_equal && lib.list_free && lib.object_unref && lib.error_free) {
                lib.ok = true;
            } else {
                snprintf(lib.load_err, sizeof lib.load_err, "Secret Service symbols missing from libsecret-1.so.0");
            }
        }
    }
    bool ok = lib.ok;
    if (!ok) set_err(lib.load_err);
    pthread_mutex_unlock(&init_lock);
    return ok;
}

static bool named(Text s) { return s.len > 0 && !memchr(s.data, 0, s.len); }

static char *dup_text(Text t) {
    char *s = malloc(t.len + 1);
    if (!s) abort();
    if (t.len) memcpy(s, t.data, t.len);
    s[t.len] = 0;
    return s;
}

static bool utf8(const uint8_t *s, size_t n) {
    for (size_t i = 0; i < n;) {
        uint8_t c = s[i];
        size_t more = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : 4;
        if (more == 4 || more >= n - i) return false;
        for (size_t k = 1; k <= more; ++k) if ((s[i + k] & 0xc0) != 0x80) return false;
        if ((c == 0xe0 && s[i + 1] < 0xa0) || (c == 0xed && s[i + 1] > 0x9f) || (c == 0xf0 && s[i + 1] < 0x90) ||
            (c == 0xf4 && s[i + 1] > 0x8f)) return false;
        i += more + 1;
    }
    return true;
}

static void free_items(GList *items) {
    for (GList *l = items; l; l = l->next) {
        if (l->data) lib.object_unref(l->data);
    }
    if (items) lib.list_free(items);
}

static int32_t open_service(bool own_file, Text file, SecretService **out) {
    if (own_file) {
        (void)file;
        set_err("file-backed keychains are not supported on Linux Secret Service");
        return KC_ERR_NO_ACCESS;
    }
    if (!load_libsecret()) return KC_ERR_NO_ACCESS;
    GError *err = NULL;
    SecretService *svc = lib.service_get_sync(SECRET_SERVICE_OPEN_SESSION, NULL, &err);
    if (!svc) {
        set_err(err && err->message ? err->message : "Secret Service daemon is unavailable");
        if (err) lib.error_free(err);
        return KC_ERR_NO_ACCESS;
    }
    *out = svc;
    return KC_OK;
}

static int32_t search_item(SecretService *svc, const char *service, const char *account, bool load_secret, GList **out_items) {
    guint flags = SECRET_SEARCH_ALL | SECRET_SEARCH_UNLOCK | (load_secret ? SECRET_SEARCH_LOAD_SECRETS : 0);
    GError *err = NULL;
    GHashTable *attrs = lib.hash_table_new(lib.str_hash, lib.str_equal);
    lib.hash_table_insert(attrs, (gpointer)"target", (gpointer)"default");
    lib.hash_table_insert(attrs, (gpointer)"service", (gpointer)service);
    lib.hash_table_insert(attrs, (gpointer)"username", (gpointer)account);
    GList *items = lib.service_search_sync(svc, &SCHEMA_SEARCH_TARGET, attrs, flags, NULL, &err);
    lib.hash_table_unref(attrs);
    if (err) {
        set_err(err->message ? err->message : "Secret Service search failed");
        lib.error_free(err);
        free_items(items);
        return KC_ERR_PLATFORM;
    }
    /* Fallback to legacy keyring v1 / 3rd-party items without a `target` attribute. */
    if (!items) {
        GHashTable *legacy = lib.hash_table_new(lib.str_hash, lib.str_equal);
        lib.hash_table_insert(legacy, (gpointer)"service", (gpointer)service);
        lib.hash_table_insert(legacy, (gpointer)"username", (gpointer)account);
        items = lib.service_search_sync(svc, &SCHEMA_SEARCH_LEGACY, legacy, flags, NULL, &err);
        lib.hash_table_unref(legacy);
        if (err) {
            set_err(err->message ? err->message : "Secret Service search failed");
            lib.error_free(err);
            free_items(items);
            return KC_ERR_PLATFORM;
        }
    }
    if (!items) return KC_ERR_NOT_FOUND;
    *out_items = items;
    return KC_OK;
}

int32_t clk_keychain_get(bool own_file, Text file, Text service, Text account, Vec *out) {
    if (!named(service) || !named(account)) { set_err("service and account must be non-empty"); return KC_ERR_PARAM; }
    SecretService *svc = NULL;
    int32_t st = open_service(own_file, file, &svc);
    if (st != KC_OK) return st;
    char *s = dup_text(service), *a = dup_text(account);
    GList *items = NULL;
    st = search_item(svc, s, a, true, &items);
    if (st == KC_OK) {
        SecretValue *val = lib.item_get_secret((SecretItem *)items->data);
        if (!val) {
            set_err("Secret Service item is locked or has no secret");
            st = KC_ERR_NO_ACCESS;
        } else {
            gsize n = 0;
            const char *data = lib.value_get(val, &n);
            uint8_t *copy = malloc(n ? n : 1);
            if (!copy) abort();
            if (n && data) memcpy(copy, data, n);
            clack_free(out->data);
            out->data = copy;
            out->len = out->cap = n;
            out->elem_size = 1;
            lib.value_unref(val);
        }
        free_items(items);
    }
    free(s);
    free(a);
    lib.object_unref(svc);
    return st;
}

int32_t clk_keychain_set(bool own_file, Text file, Text service, Text account, Vec *secret) {
    if (!named(service) || !named(account)) { set_err("service and account must be non-empty"); return KC_ERR_PARAM; }
    SecretService *svc = NULL;
    int32_t st = open_service(own_file, file, &svc);
    if (st != KC_OK) return st;
    char *s = dup_text(service), *a = dup_text(account);
    const char *data = secret->len ? (const char *)secret->data : "";
    const char *mime = utf8(secret->data, secret->len) ? "text/plain" : "application/octet-stream";
    SecretValue *val = lib.value_new(data, (gssize)secret->len, mime);
    if (!val) {
        set_err("failed to create SecretValue");
        free(s); free(a); lib.object_unref(svc);
        return KC_ERR_PLATFORM;
    }

    GList *items = NULL;
    st = search_item(svc, s, a, false, &items);
    if (st == KC_OK) {
        GError *err = NULL;
        gboolean ok = lib.item_set_secret_sync((SecretItem *)items->data, val, NULL, &err);
        if (!ok) {
            set_err(err && err->message ? err->message : "Secret Service update failed");
            if (err) lib.error_free(err);
            st = KC_ERR_PLATFORM;
        }
        free_items(items);
    } else if (st == KC_ERR_NOT_FOUND) {
        st = KC_OK;
        GError *err = NULL;
        GHashTable *attrs = lib.hash_table_new(lib.str_hash, lib.str_equal);
        lib.hash_table_insert(attrs, (gpointer)"target", (gpointer)"default");
        lib.hash_table_insert(attrs, (gpointer)"service", (gpointer)s);
        lib.hash_table_insert(attrs, (gpointer)"username", (gpointer)a);
        lib.hash_table_insert(attrs, (gpointer)"application", (gpointer)"rust-keyring-client");
        size_t lcap = strlen(s) + strlen(a) + 64;
        char *label = malloc(lcap);
        if (!label) abort();
        snprintf(label, lcap, "Password for '%s' on '%s'", a, s);
        gboolean ok = lib.service_store_sync(svc, &SCHEMA_STORE, attrs, "default", label, val, NULL, &err);
        free(label);
        lib.hash_table_unref(attrs);
        if (!ok) {
            set_err(err && err->message ? err->message : "Secret Service store failed");
            if (err) lib.error_free(err);
            st = KC_ERR_NO_ACCESS;
        }
    }

    lib.value_unref(val);
    free(s);
    free(a);
    lib.object_unref(svc);
    return st;
}

int32_t clk_keychain_delete(bool own_file, Text file, Text service, Text account) {
    if (!named(service) || !named(account)) { set_err("service and account must be non-empty"); return KC_ERR_PARAM; }
    SecretService *svc = NULL;
    int32_t st = open_service(own_file, file, &svc);
    if (st != KC_OK) return st;
    char *s = dup_text(service), *a = dup_text(account);
    GList *items = NULL;
    st = search_item(svc, s, a, false, &items);
    if (st == KC_OK) {
        GError *err = NULL;
        gboolean ok = lib.item_delete_sync((SecretItem *)items->data, NULL, &err);
        if (!ok) {
            set_err(err && err->message ? err->message : "Secret Service delete failed");
            if (err) lib.error_free(err);
            st = KC_ERR_PLATFORM;
        }
        free_items(items);
    }
    free(s);
    free(a);
    lib.object_unref(svc);
    return st;
}

bool clk_keychain_text(Vec *bytes, Text *out) {
    if (!utf8(bytes->data, bytes->len)) return false;
    if (bytes->len) {
        char *copy = malloc(bytes->len + 1);
        if (!copy) abort();
        memcpy(copy, bytes->data, bytes->len);
        copy[bytes->len] = 0;
        if (out->cap) clack_free(out->data);
        out->data = copy;
        out->len = out->cap = bytes->len;
    }
    return true;
}

void clk_keychain_wipe(Vec *secret) {
    if (secret->cap) explicit_bzero(secret->data, secret->cap);
}

void clk_keychain_message(int32_t status, Text *out) {
    const char *msg = last_msg[0] ? last_msg
        : status == KC_ERR_NOT_FOUND ? "no matching item in Secret Service"
        : status == KC_ERR_NO_ACCESS ? "Secret Service unavailable"
        : status == KC_ERR_PARAM ? "invalid service or account"
        : "Secret Service error";
    size_t n = strlen(msg);
    char *copy = strdup(msg);
    if (!copy) abort();
    if (out->cap) clack_free(out->data);
    out->data = copy;
    out->len = out->cap = n;
}
