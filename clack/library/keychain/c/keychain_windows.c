extern void clack_free(void *);
/* Windows Credential Manager backend (CredReadW / CredWriteW / CredDeleteW).
 * Uses the exact target name of Rust keyring 3.6.3 ("<account>.<service>") with
 * CRED_TYPE_GENERIC and CRED_PERSIST_ENTERPRISE so saved licenses are found unchanged.
 * One credential holds 2560 bytes. A longer secret is kept in pieces, each a credential of its own: the credential with
 * the usual name then says how many there are, and its comment that it does.
 * No plain-text fallback. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincred.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *data; size_t len, cap; } Text;
typedef struct { uint8_t *data; size_t len, cap, elem_size; } Vec;

enum {
    KC_OK = 0,
    KC_ERR_PARAM = -50,
    KC_ERR_NO_ACCESS = -25291,
    KC_ERR_NOT_FOUND = -25300,
    KC_ERR_PLATFORM = -1
};

static _Thread_local char last_msg[512];

static void set_err(const char *msg) {
    if (!msg) { last_msg[0] = 0; return; }
    snprintf(last_msg, sizeof last_msg, "%s", msg);
}

static int32_t map_win_error(DWORD err) {
    if (err == ERROR_NOT_FOUND) {
        set_err("Windows ERROR_NOT_FOUND");
        return KC_ERR_NOT_FOUND;
    }
    if (err == ERROR_NO_SUCH_LOGON_SESSION) {
        set_err("Windows ERROR_NO_SUCH_LOGON_SESSION");
        return KC_ERR_NO_ACCESS;
    }
    WCHAR wbuf[256];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, err, 0, wbuf, (DWORD)(sizeof wbuf / sizeof *wbuf), NULL);
    if (n > 0) {
        while (n > 0 && (wbuf[n - 1] == L'\r' || wbuf[n - 1] == L'\n')) wbuf[--n] = 0;
        int m = WideCharToMultiByte(CP_UTF8, 0, wbuf, (int)n, last_msg, (int)sizeof last_msg - 1, NULL, NULL);
        if (m > 0) { last_msg[m] = 0; return KC_ERR_PLATFORM; }
    }
    snprintf(last_msg, sizeof last_msg, "Windows error code %lu", (unsigned long)err);
    return KC_ERR_PLATFORM;
}

static bool named(Text s) { return s.len > 0 && !memchr(s.data, 0, s.len); }

static WCHAR *utf8_to_wide(const char *s, size_t len) {
    if (len == 0) {
        WCHAR *empty = calloc(1, sizeof(WCHAR));
        if (!empty) abort();
        return empty;
    }
    int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)len, NULL, 0);
    if (need <= 0) return NULL;
    WCHAR *w = malloc(((size_t)need + 1) * sizeof(WCHAR));
    if (!w) abort();
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)len, w, need) != need) {
        free(w);
        return NULL;
    }
    w[need] = 0;
    return w;
}

/* keyring 3.6.3 target name on Windows: "<account>.<service>". */
static WCHAR *make_target(Text service, Text account) {
    size_t n = account.len + 1 + service.len;
    char *joined = malloc(n + 1);
    if (!joined) abort();
    memcpy(joined, account.data, account.len);
    joined[account.len] = '.';
    memcpy(joined + account.len + 1, service.data, service.len);
    joined[n] = 0;
    WCHAR *w = utf8_to_wide(joined, n);
    free(joined);
    return w;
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

#define PIECE 2560  /* CRED_MAX_CREDENTIAL_BLOB_SIZE of Windows 7 and later; the header of MinGW still says 512 */
#define MOST_PIECES 256
#define IN_PIECES L"clack: a secret in pieces"

/* What the credential with the usual name holds of a secret in pieces. */
typedef struct { uint32_t pieces, len; uint64_t which; } Pieces;

static WCHAR *piece_name(const WCHAR *target, uint64_t which, uint32_t i) {
    size_t room = wcslen(target) + 48;
    WCHAR *w = malloc(room * sizeof *w);
    if (!w) abort();
    swprintf(w, room, L"%ls/%08lx%08lx/%lu", target, (unsigned long)(which >> 32), (unsigned long)which, (unsigned long)i);
    return w;
}

static bool in_pieces(const CREDENTIALW *cred, Pieces *out) {
    if (!cred->Comment || wcscmp(cred->Comment, IN_PIECES) || cred->CredentialBlobSize != sizeof *out) return false;
    memcpy(out, cred->CredentialBlob, sizeof *out);
    return out->pieces && out->pieces <= MOST_PIECES && out->len > (out->pieces - 1) * PIECE && out->len <= out->pieces * PIECE;
}

static void free_credential(PCREDENTIALW cred) {
    if (cred->CredentialBlobSize) SecureZeroMemory(cred->CredentialBlob, cred->CredentialBlobSize);
    CredFree(cred);
}

static DWORD write_one(WCHAR *target, WCHAR *user, const wchar_t *comment, const void *data, size_t n) {
    uint8_t *blob = malloc(n ? n : 1);
    WCHAR *said = _wcsdup(comment);
    if (!blob || !said) abort();
    if (n) memcpy(blob, data, n);
    CREDENTIALW cred;
    ZeroMemory(&cred, sizeof cred);
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = target;
    cred.Comment = said;
    cred.CredentialBlobSize = (DWORD)n;
    cred.CredentialBlob = n ? blob : NULL;
    cred.Persist = CRED_PERSIST_ENTERPRISE;
    cred.TargetAlias = L"";
    cred.UserName = user;
    DWORD err = CredWriteW(&cred, 0) ? 0 : GetLastError();
    SecureZeroMemory(blob, n);
    free(blob);
    free(said);
    return err;
}

static void delete_pieces(const WCHAR *target, Pieces of) {
    for (uint32_t i = 0; i < of.pieces; ++i) {
        WCHAR *name = piece_name(target, of.which, i);
        CredDeleteW(name, CRED_TYPE_GENERIC, 0);
        free(name);
    }
}

/* One at a time in this session: who reads a secret in pieces finds those that belong together. */
static HANDLE enter(void) {
    HANDLE m = CreateMutexW(NULL, FALSE, L"Local\\clack-keychain");
    if (m) WaitForSingleObject(m, 10000);
    return m;
}
static void leave(HANDLE m) { if (m) { ReleaseMutex(m); CloseHandle(m); } }

static int32_t get(const WCHAR *target, Vec *out) {
    PCREDENTIALW cred = NULL;
    if (!CredReadW(target, CRED_TYPE_GENERIC, 0, &cred)) return map_win_error(GetLastError());
    Pieces of;
    bool parts = in_pieces(cred, &of);
    size_t n = parts ? of.len : cred->CredentialBlobSize;
    uint8_t *copy = malloc(n ? n : 1);
    if (!copy) abort();
    if (!parts && n) memcpy(copy, cred->CredentialBlob, n);
    free_credential(cred);
    for (uint32_t i = 0; parts && i < of.pieces; ++i) {
        size_t at = (size_t)i * PIECE, want = n - at < PIECE ? n - at : PIECE;
        WCHAR *name = piece_name(target, of.which, i);
        BOOL ok = CredReadW(name, CRED_TYPE_GENERIC, 0, &cred);
        free(name);
        bool whole = ok && cred->CredentialBlobSize == want;
        if (whole) memcpy(copy + at, cred->CredentialBlob, want);
        if (ok) free_credential(cred);
        if (!whole) {
            SecureZeroMemory(copy, n);
            free(copy);
            set_err("a piece of the secret is missing from Windows Credential Manager");
            return KC_ERR_PLATFORM;
        }
    }
    clack_free(out->data);
    out->data = copy;
    out->len = out->cap = n;
    out->elem_size = 1;
    return KC_OK;
}

static int32_t set(WCHAR *target, WCHAR *user, const Vec *secret) {
    Pieces before = {0}, now = {0};
    PCREDENTIALW cred = NULL;
    if (CredReadW(target, CRED_TYPE_GENERIC, 0, &cred)) {
        if (!in_pieces(cred, &before)) before.pieces = 0;
        free_credential(cred);
    }
    DWORD err = 0;
    if (secret->len <= PIECE) err = write_one(target, user, L"keyring v3.6.3", secret->data, secret->len);
    else {
        /* New pieces first, then the credential that names them: until that is written the secret of before holds. */
        LUID one;
        FILETIME t;
        if (!AllocateLocallyUniqueId(&one)) return map_win_error(GetLastError());
        GetSystemTimeAsFileTime(&t);
        now.which = ((uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime) ^ ((uint64_t)one.LowPart << 40);
        now.len = (uint32_t)secret->len;
        now.pieces = (uint32_t)((secret->len + PIECE - 1) / PIECE);
        for (uint32_t i = 0; !err && i < now.pieces; ++i) {
            size_t at = (size_t)i * PIECE, n = secret->len - at < PIECE ? secret->len - at : PIECE;
            WCHAR *name = piece_name(target, now.which, i);
            err = write_one(name, user, L"clack: a piece of a secret", secret->data + at, n);
            free(name);
        }
        if (!err) err = write_one(target, user, IN_PIECES, &now, sizeof now);
        if (err) delete_pieces(target, now);
    }
    if (err) return map_win_error(err);
    delete_pieces(target, before);
    return KC_OK;
}

static int32_t delete(const WCHAR *target) {
    Pieces of = {0};
    PCREDENTIALW cred = NULL;
    if (CredReadW(target, CRED_TYPE_GENERIC, 0, &cred)) {
        if (!in_pieces(cred, &of)) of.pieces = 0;
        free_credential(cred);
    }
    if (!CredDeleteW(target, CRED_TYPE_GENERIC, 0)) return map_win_error(GetLastError());
    delete_pieces(target, of);
    return KC_OK;
}

enum { GET, SET, DELETE_ };
static int32_t use(int what, bool own_file, Text service, Text account, Vec *secret) {
    if (own_file) { set_err("file-backed keychains are not supported on Windows Credential Manager"); return KC_ERR_NO_ACCESS; }
    if (!named(service) || !named(account)) { set_err("service and account must be non-empty"); return KC_ERR_PARAM; }
    if (what == SET && secret->len > (size_t)MOST_PIECES * PIECE) { set_err("the secret is longer than 640 KiB"); return KC_ERR_PARAM; }
    WCHAR *target = make_target(service, account), *user = utf8_to_wide(account.data, account.len);
    int32_t done = KC_ERR_PARAM;
    if (!target || !user) set_err("invalid UTF-8 in service or account");
    else {
        HANDLE m = enter();
        done = what == GET ? get(target, secret) : what == SET ? set(target, user, secret) : delete(target);
        leave(m);
    }
    free(target);
    free(user);
    return done;
}

int32_t clk_keychain_get(bool own_file, Text file, Text service, Text account, Vec *out) { (void)file; return use(GET, own_file, service, account, out); }
int32_t clk_keychain_set(bool own_file, Text file, Text service, Text account, Vec *secret) { (void)file; return use(SET, own_file, service, account, secret); }
int32_t clk_keychain_delete(bool own_file, Text file, Text service, Text account) { (void)file; return use(DELETE_, own_file, service, account, NULL); }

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
    if (secret->cap) SecureZeroMemory(secret->data, secret->cap);
}

void clk_keychain_message(int32_t status, Text *out) {
    const char *msg = last_msg[0] ? last_msg
        : status == KC_ERR_NOT_FOUND ? "Windows ERROR_NOT_FOUND"
        : status == KC_ERR_NO_ACCESS ? "Windows credential store unavailable"
        : status == KC_ERR_PARAM ? "invalid service or account"
        : "Windows Credential Manager error";
    size_t n = strlen(msg);
    char *copy = _strdup(msg);
    if (!copy) abort();
    if (out->cap) clack_free(out->data);
    out->data = copy;
    out->len = out->cap = n;
}
