extern void clack_free(void *);
/* Direct Win32 CredReadW / CredWriteW check to verify keyring 3.6.3 target-name and UTF-16LE parity. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincred.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *data; size_t len, cap; } Str;
typedef struct { uint8_t *data; size_t len, cap, elem_size; } Vec;

static WCHAR *to_wide(Str s) {
    int need = MultiByteToWideChar(CP_UTF8, 0, s.data, (int)s.len, NULL, 0);
    if (need <= 0) return NULL;
    WCHAR *w = malloc(((size_t)need + 1) * sizeof(WCHAR));
    if (!w) abort();
    MultiByteToWideChar(CP_UTF8, 0, s.data, (int)s.len, w, need);
    w[need] = 0;
    return w;
}

bool clk_test_win_read_raw(Str target, Vec *out) {
    WCHAR *w = to_wide(target);
    if (!w) return false;
    PCREDENTIALW cred = NULL;
    BOOL ok = CredReadW(w, CRED_TYPE_GENERIC, 0, &cred);
    free(w);
    if (!ok) return false;
    size_t n = cred->CredentialBlobSize;
    uint8_t *copy = malloc(n ? n : 1);
    if (!copy) abort();
    if (n && cred->CredentialBlob) memcpy(copy, cred->CredentialBlob, n);
    CredFree(cred);
    clack_free(out->data);
    out->data = copy;
    out->len = out->cap = n;
    out->elem_size = 1;
    return true;
}

/* How many credentials have names that begin with `target`. */
int64_t clk_test_win_count(Str target) {
    WCHAR *w = to_wide(target), like[400];
    if (!w) return -1;
    _snwprintf(like, 400, L"%ls*", w);
    free(w);
    DWORD n = 0;
    PCREDENTIALW *all = NULL;
    if (!CredEnumerateW(like, 0, &n, &all)) return GetLastError() == ERROR_NOT_FOUND ? 0 : -1;
    CredFree(all);
    return n;
}
