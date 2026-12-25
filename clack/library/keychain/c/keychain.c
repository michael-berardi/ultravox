extern void clack_free(void *);
/* Generic passwords through the SecKeychain calls of the Security framework. Apple marks them deprecated, but they are what
 * the file keychains (the login keychain) are read with, and what made the items that existing programs have. */
#define __STDC_WANT_LIB_EXT1__ 1
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <Security/Security.h>

/* The layouts of a Clack &str / String and Vec. */
typedef struct { char *data; size_t len, cap; } Text;
typedef struct { uint8_t *data; size_t len, cap, elem_size; } Vec;

/* One call at a time: when one thread deletes or changes an item while another one uses the same keychain, the Security
 * framework takes its own locks in opposite orders, and both wait for ever. */
static pthread_mutex_t one_at_a_time = PTHREAD_MUTEX_INITIALIZER;

/* The login keychain, or the keychain file at `file`. */
static OSStatus open_store(bool own_file, Text file, SecKeychainRef *store) {
    if (!own_file) return SecKeychainCopyDomainDefault(kSecPreferencesDomainUser, store);
    if (!file.len || memchr(file.data, 0, file.len)) return errSecParam;
    char *path = strndup(file.data, file.len);
    if (!path) abort();
    OSStatus status = SecKeychainOpen(path, store);
    free(path);
    if (status != errSecSuccess) return status;
    /* Opening succeeds for a file that is not there, and a search in it then says "no such item". */
    SecKeychainStatus state = 0;
    status = SecKeychainGetStatus(*store, &state);
    if (status != errSecSuccess) CFRelease(*store);
    return status;
}

/* An empty service or account would match any item. */
static bool named(Text service, Text account) {
    return service.len && account.len && service.len <= UINT32_MAX && account.len <= UINT32_MAX;
}

static OSStatus find(SecKeychainRef store, Text service, Text account, UInt32 *n, void **data, SecKeychainItemRef *item) {
    return SecKeychainFindGenericPassword(store, (UInt32)service.len, service.data, (UInt32)account.len, account.data, n, data, item);
}

static OSStatus get_item(bool own_file, Text file, Text service, Text account, Vec *out) {
    if (!named(service, account)) return errSecParam;
    SecKeychainRef store = NULL;
    OSStatus status = open_store(own_file, file, &store);
    if (status != errSecSuccess) return status;
    UInt32 n = 0;
    void *data = NULL;
    status = find(store, service, account, &n, &data, NULL);
    if (status == errSecSuccess) {
        uint8_t *copy = malloc(n ? n : 1);
        if (!copy) abort();
        if (n) memcpy(copy, data, n);
        clack_free(out->data);
        out->data = copy;
        out->len = out->cap = n;
        out->elem_size = 1;
        if (n) memset_s(data, n, 0, n);
        SecKeychainItemFreeContent(NULL, data);
    }
    CFRelease(store);
    return status;
}

static OSStatus set_item(bool own_file, Text file, Text service, Text account, Vec *secret) {
    if (!named(service, account) || secret->len > UINT32_MAX) return errSecParam;
    SecKeychainRef store = NULL;
    OSStatus status = open_store(own_file, file, &store);
    if (status != errSecSuccess) return status;
    SecKeychainItemRef item = NULL;
    const void *data = secret->len ? (const void *)secret->data : "";
    /* Another program may make or delete the item between the two steps: then look again. */
    for (int attempt = 0; attempt < 8; ++attempt) {
        status = find(store, service, account, NULL, NULL, &item);
        if (status == errSecSuccess) {
            status = SecKeychainItemModifyAttributesAndData(item, NULL, (UInt32)secret->len, data);
            CFRelease(item);
            if (status != errSecItemNotFound && status != errSecInvalidItemRef) break;
        } else if (status == errSecItemNotFound) {
            status = SecKeychainAddGenericPassword(store, (UInt32)service.len, service.data, (UInt32)account.len, account.data,
                                                   (UInt32)secret->len, data, NULL);
            if (status != errSecDuplicateItem) break;
        } else break;
    }
    CFRelease(store);
    return status;
}

static OSStatus delete_item(bool own_file, Text file, Text service, Text account) {
    if (!named(service, account)) return errSecParam;
    SecKeychainRef store = NULL;
    OSStatus status = open_store(own_file, file, &store);
    if (status != errSecSuccess) return status;
    SecKeychainItemRef item = NULL;
    status = find(store, service, account, NULL, NULL, &item);
    if (status == errSecSuccess) {
        status = SecKeychainItemDelete(item);
        CFRelease(item);
    }
    CFRelease(store);
    return status;
}

int32_t clk_keychain_get(bool own_file, Text file, Text service, Text account, Vec *out) {
    pthread_mutex_lock(&one_at_a_time);
    OSStatus status = get_item(own_file, file, service, account, out);
    pthread_mutex_unlock(&one_at_a_time);
    return status;
}

int32_t clk_keychain_set(bool own_file, Text file, Text service, Text account, Vec *secret) {
    pthread_mutex_lock(&one_at_a_time);
    OSStatus status = set_item(own_file, file, service, account, secret);
    pthread_mutex_unlock(&one_at_a_time);
    return status;
}

int32_t clk_keychain_delete(bool own_file, Text file, Text service, Text account) {
    pthread_mutex_lock(&one_at_a_time);
    OSStatus status = delete_item(own_file, file, service, account);
    pthread_mutex_unlock(&one_at_a_time);
    return status;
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

/* Copies `bytes` into the empty String `out` if they are UTF-8. Checked here and not by a CFString, which would keep a copy
 * of the secret in memory that nothing wipes. */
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

/* All of the reserved memory, not only the part in use. */
void clk_keychain_wipe(Vec *secret) {
    if (secret->cap) memset_s(secret->data, secret->cap, 0, secret->cap);
}

/* The system's words for a status. */
void clk_keychain_message(int32_t status, Text *out) {
    CFStringRef s = SecCopyErrorMessageString(status, NULL);
    char buffer[512];
    if (s && CFStringGetCString(s, buffer, sizeof buffer, kCFStringEncodingUTF8) && buffer[0]) {
        size_t n = strlen(buffer);
        char *copy = strdup(buffer);
        if (!copy) abort();
        if (out->cap) clack_free(out->data);
        out->data = copy;
        out->len = out->cap = n;
    }
    if (s) CFRelease(s);
}
