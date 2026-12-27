/* Phonon-2 (Fermion Research, from NVIDIA Parakeet TDT 0.6B v3): log-mel features -> five-value encoder -> projector -> greedy
 * transducer decoder. The encoder and decoder are the two libraries in third_party/phonon2; this file loads the model for them,
 * runs the steps in between, and cuts long audio into windows. */
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif
#include "uv_internal.h"
#include <math.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#elif defined(__GLIBC__)
#include <malloc.h>
#endif

enum { LAYERS = 24, D_MODEL = 1024, FF_DIM = 4096, HEADS = 8, KERNEL = 9, SUB_CHANNELS = 256, PROJ = 640, DURATIONS = 5, BLANK = 8192, MAX_SYMBOLS = 10, MATRICES = 11, VECTORS = 17 };
#define MODEL_BYTES 177438361ll
#define SILENCE 1e-4f

/* ---- The two libraries ---- */

typedef void *H;
static struct {
    int32_t (*cpu_abi_version)(void), (*enc_abi_version)(void), (*tdt_abi_version)(void);
    void (*cpu_set_threads)(int32_t), (*tdt_set_threads)(int32_t);
    H (*cpu_create)(int32_t rows, int32_t cols, const void *plane_a, const void *plane_b, const void *lo, const void *hi, int32_t flags);
    float (*cpu_enable_onedot)(H);
    void (*cpu_destroy)(H), (*enc_destroy)(H), (*tdt_destroy)(H);
    H (*enc_create)(int32_t layers, int32_t d_model, int32_t ff, int32_t heads, int32_t kernel, int32_t mels, int32_t channels);
    int32_t (*enc_set_subsampling)(H, const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *);
    int32_t (*enc_set_layer)(H, int32_t layer, const H *matrices, const void *const *vectors);
    int32_t (*enc_out_len)(H, int32_t frames);
    int32_t (*enc_forward)(H, const float *features, int32_t frames, float *out);
    H (*tdt_create)(int32_t rows, int32_t cols, int32_t hidden, int32_t head, int32_t durations_count, const int32_t *durations, int32_t blank, int32_t max_symbols,
                    const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *,
                    const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *, const void *);
    int32_t (*tdt_decode)(H, const float *projected, int32_t frames, int32_t *ids, int32_t cap);
    bool ready;
} api;
/* Names and SHA-256 as in third_party/phonon2/SHA256SUMS.txt; tests/run.sh compares. HOMES: where a program has its own copies,
 * from its folder. */
#ifdef __APPLE__
static const char *const LIBRARY[2] = {"libphonon2_enc-macos-arm64.dylib", "libphonon2_tdt-macos-arm64.dylib"};
static const char *const LIBRARY_SHA256[2] = {"7ca2c72b6d1b686608b3ab1370f8b317b9638e774ddfa854b33c7cdf6ca43e09", "7b2dfe0bc52d5ad6e68105e81290164261fc85ea240a88472698995b16cc83cf"};
static const char *const HOMES[] = {"../Frameworks"};
#define HOME_TEXT "Contents/Frameworks"
#elif defined _WIN32
static const char *const LIBRARY[2] = {"phonon2_enc-windows-x64.dll", "phonon2_tdt-windows-x64.dll"};
static const char *const LIBRARY_SHA256[2] = {"66c62e71db231202fd2cf3a9eb3a7fb0346eaab2cf021f37b626df041ea9d1fe", "dfb124f36840fb50f670c610aab75fd4288b80e4c14f04adb1daeb2a52aa6bef"};
static const char *const HOMES[] = {"phonon2"};
#define HOME_TEXT "the folder phonon2 beside the program"
#else
static const char *const LIBRARY[2] = {"libphonon2_enc-linux-x86_64.so", "libphonon2_tdt-linux-x86_64.so"};
static const char *const LIBRARY_SHA256[2] = {"8b0beb8c7dc4e4239b4f3348b28750530739711e9204a411e8ff8eceeabe20a3", "3c0bea612b60c053865fbb6f315b39b481bc37f0429fa4608cdaed4d11d1b468"};
static const char *const HOMES[] = {"phonon2", "../lib/ultravox/phonon2"};
#define HOME_TEXT "the folder phonon2 beside the program or ../lib/ultravox/phonon2"
#endif
static char library_dir[UV_PATH];
static pthread_mutex_t slot_lock = PTHREAD_MUTEX_INITIALIZER;   /* library_dir, api and the loaded engine */
static pthread_mutex_t running = PTHREAD_MUTEX_INITIALIZER;     /* one decode at a time, whichever engine it uses */

void uv_speech_library_dir(const char *dir) {
    pthread_mutex_lock(&slot_lock);
    strlcpy(library_dir, dir ? dir : "", sizeof library_dir);
    pthread_mutex_unlock(&slot_lock);
}

static bool same_sha256(const char *path, const char *wanted) {
    uint8_t block[65536], digest[32];
    char hex[65];
    int fd = uv_open(path, O_RDONLY | O_CLOEXEC, 0);
    if (fd < 0) return false;
    uv_sha256 sum;
    uv_sha256_begin(&sum);
    ssize_t n;
    while ((n = read(fd, block, sizeof block)) > 0) uv_sha256_add(&sum, block, (size_t)n);
    close(fd);
    uv_sha256_end(&sum, digest);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    return n == 0 && !strcmp(hex, wanted);
}

/* The program's own copies come first. On macOS they are signed with the app, which changes them, and the hardened runtime
 * accepts no others; elsewhere their checksum counts like that of any other copy. */
static bool library_paths(char out[2][UV_PATH], uv_error *err) {
    char program[UV_PATH];
    uv_stat st;
    bool own = false;
    if (uv_program_dir(program))
        for (size_t h = 0; !own && h < sizeof HOMES / sizeof *HOMES; h++) {
            own = true;
            for (int i = 0; i < 2; i++) own = snprintf(out[i], UV_PATH, "%s/%s/%s", program, HOMES[h], LIBRARY[i]) < UV_PATH && !uv_stat_path(out[i], true, &st) && st.file && own;
        }
#ifdef __APPLE__
    if (own) return true;
#endif
    if (!own && !*library_dir) return uv_fail(err, UV_ERR_NATIVE, "the app has no copy of %s in " HOME_TEXT, LIBRARY[0]);
    for (int i = 0; i < 2; i++) {
        if (!own && (snprintf(out[i], UV_PATH, "%s/%s", library_dir, LIBRARY[i]) >= UV_PATH || uv_stat_path(out[i], true, &st))) return uv_fail(err, UV_ERR_NATIVE, "%s is missing", out[i]);
        if (!same_sha256(out[i], LIBRARY_SHA256[i])) return uv_fail(err, UV_ERR_NATIVE, "%s does not match its pinned sha256", out[i]);
    }
    return true;
}

static int32_t thread_count(void) {
    bool fast;
    int32_t n = uv_cores(&fast);
    return fast ? n : n >= 32 ? 16 : n >= 12 ? n / 2 : n > 0 ? n : 1;
}

static bool load_api(uv_error *err) {
    char path[2][UV_PATH], why[1024];
    if (api.ready) return true;
#ifdef __x86_64__
    if (!__builtin_cpu_supports("avx2") || !__builtin_cpu_supports("fma")) return uv_fail(err, UV_ERR_NATIVE, "Phonon-2 needs a processor with AVX2 (most since 2013); this one has none");
#endif
    if (!library_paths(path, err)) return false;
    void *lib[2];
    for (int i = 0; i < 2; i++)
        if (!(lib[i] = uv_library(path[i], why, sizeof why))) return uv_fail(err, UV_ERR_NATIVE, "load %s", why);
#define SYMBOL(l, name) if (!(*(void **)&api.name = uv_symbol(lib[l], "phonon2_" #name))) return uv_fail(err, UV_ERR_NATIVE, "symbol phonon2_" #name " is missing")
    SYMBOL(0, cpu_abi_version); SYMBOL(0, enc_abi_version); SYMBOL(0, cpu_set_threads); SYMBOL(0, cpu_create);
    SYMBOL(0, cpu_destroy); SYMBOL(0, cpu_enable_onedot); SYMBOL(0, enc_create); SYMBOL(0, enc_set_subsampling);
    SYMBOL(0, enc_set_layer); SYMBOL(0, enc_out_len); SYMBOL(0, enc_forward); SYMBOL(0, enc_destroy);
    SYMBOL(1, tdt_abi_version); SYMBOL(1, tdt_create); SYMBOL(1, tdt_decode); SYMBOL(1, tdt_set_threads); SYMBOL(1, tdt_destroy);
    int cpu = api.cpu_abi_version(), enc = api.enc_abi_version(), tdt = api.tdt_abi_version();
    if (cpu != 1 || enc != 1 || tdt != 1) return uv_fail(err, UV_ERR_NATIVE, "unexpected ABI versions (gemm %d, encoder %d, decoder %d); expected 1/1/1", cpu, enc, tdt);
    /* Once: this rebuilds the thread pools, which every engine shares, and would pull them away from a running decode. */
    api.cpu_set_threads(thread_count());
    api.tdt_set_threads(thread_count());
    api.ready = true;
    return true;
}

/* ---- JSON: just enough to walk config.json and the model's index. `p` is NULL where something is wrong. ---- */

static const char *space(const char *p) { while (p && *p && strchr(" \t\r\n", *p)) p++; return p; }
static int hex4(const char *p) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v << 4 | d;
    }
    return v;
}
/* Reads a string into `out` (NULL to skip it) as UTF-8 and returns what follows. `out` needs the room of the source text. */
static const char *string(const char *p, char *out) {
    if (!p || *p++ != '"') return NULL;
    for (; *p != '"'; p++) {
        if (!*p) return NULL;
        uint32_t c = (uint8_t)*p;
        if (c != '\\') {
            if (out) *out++ = *p;
            continue;
        }
        const char *plain = "\"\\/bfnrt", *real = "\"\\/\b\f\n\r\t", *k = *++p ? strchr(plain, *p) : NULL;
        if (k) c = (uint8_t)real[k - plain];
        else {
            int v = *p == 'u' ? hex4(p + 1) : -1;
            if (v < 0) return NULL;
            p += 4, c = (uint32_t)v;
            if (c >= 0xd800 && c < 0xdc00 && p[1] == '\\' && p[2] == 'u' && (v = hex4(p + 3)) >= 0xdc00 && v < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + ((uint32_t)v - 0xdc00), p += 6;
        }
        if (!out) continue;
        if (c < 0x80) *out++ = (char)c;
        else if (c < 0x800) *out++ = (char)(0xc0 | c >> 6), *out++ = (char)(0x80 | (c & 63));
        else if (c < 0x10000) *out++ = (char)(0xe0 | c >> 12), *out++ = (char)(0x80 | (c >> 6 & 63)), *out++ = (char)(0x80 | (c & 63));
        else *out++ = (char)(0xf0 | c >> 18), *out++ = (char)(0x80 | (c >> 12 & 63)), *out++ = (char)(0x80 | (c >> 6 & 63)), *out++ = (char)(0x80 | (c & 63));
    }
    if (out) *out = 0;
    return p + 1;
}
static const char *skip(const char *p) {
    p = space(p);
    if (!p || !*p) return NULL;
    if (*p == '"') return string(p, NULL);
    if (*p != '{' && *p != '[') return p + strcspn(p, ",]} \t\r\n");
    for (int depth = 0; p && *p;) {
        if (*p == '"') p = string(p, NULL);
        else {
            depth += (*p == '{' || *p == '[') - (*p == '}' || *p == ']');
            p++;
            if (!depth) return p;
        }
    }
    return NULL;
}
/* The value of a key in the object at p. */
static const char *member(const char *p, const char *key) {
    char name[64];
    p = space(p);
    if (!p || *p != '{') return NULL;
    for (p = space(p + 1); p && *p == '"'; p = space(p + 1)) {
        const char *end = string(p, NULL);
        bool fits = end && end - p < (ptrdiff_t)sizeof name;
        if (fits) string(p, name);
        p = space(end);
        if (!p || *p != ':') return NULL;
        p = space(p + 1);
        if (fits && !strcmp(name, key)) return p;
        p = space(skip(p));
        if (!p || *p != ',') return NULL;
    }
    return NULL;
}
/* Walks an array: first(p), then next(p) until NULL. */
static const char *first(const char *p) { p = space(p); return p && *p == '[' && *(p = space(p + 1)) != ']' ? p : NULL; }
static const char *next(const char *p) { p = space(skip(p)); return p && *p == ',' ? space(p + 1) : NULL; }

/* ---- model.fermion: u64 length of a JSON index, the index, then the blobs in its order ---- */

typedef struct {
    char name[96], kind[16];
    size_t rows, cols, total, size;
    int64_t at;
    uint8_t *blob;                          /* as in the file; freed as soon as it is not needed */
    uint8_t *made;                          /* planes A and B, or widened integers, and then the row scales */
    const uint8_t *lo, *hi;                 /* half-precision row scales (integers have only `lo`) */
    bool bad;
} Record;
typedef struct { int fd; Record *records; size_t count; } Container;

static float half(uint16_t bits) {
    uint32_t sign = (bits & 0x8000u) << 16, exponent = bits >> 10 & 31, fraction = bits & 1023;
    float f;
    if (!exponent) f = (float)fraction * 0x1p-24f;
    uint32_t v = (exponent == 31 ? 255 : exponent + 112) << 23 | fraction << 13;
    if (exponent) memcpy(&f, &v, 4);
    return sign ? -f : f;
}

/* Five digits of base 3 per byte: 0, 1, 2 for -, zero, +. A bit per nonzero value says whether it has the row's large or small
 * magnitude. The engine wants two planes of 2-bit codes: the sign, and the sign only where the magnitude is large. */
static uint16_t sign_of[256], large_of[256][32];
static uint8_t nonzero_of[256];
static void make_tables(void) {
    for (int x = 0; x < 256; x++) {
        int digit[5], v = x;
        for (int k = 0; k < 5; k++, v /= 3) digit[k] = v % 3, sign_of[x] |= (uint16_t)(digit[k] << 2 * k), nonzero_of[x] += digit[k] != 1;
        for (int bits = 0; bits < 32; bits++)
            for (int k = 0, bit = 0; k < 5; k++) large_of[x][bits] |= (uint16_t)((digit[k] != 1 && bits >> bit++ & 1 ? digit[k] : 1) << 2 * k);
    }
}

static void five_value(Record *r) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, make_tables);
    size_t rows = r->rows, cols = r->cols, row_bytes = (cols + 4) / 5, trits = rows * row_bytes, tail = cols % 5, nonzero = 0;
    r->bad = true;
    if (cols % 4 || !cols || r->size < trits + 4 * rows) return;
    /* A row's last byte may hold digits past its end, which do not count. */
    uint16_t keep = tail ? (uint16_t)((1 << 2 * tail) - 1) : 0x3ff;
    for (size_t i = 0; i < rows; i++) {
        const uint8_t *t = r->blob + i * row_bytes;
        for (size_t b = 0; b + 1 < row_bytes; b++) nonzero += nonzero_of[t[b]];
        for (size_t k = 0; k < (tail ? tail : 5); k++) nonzero += (sign_of[t[row_bytes - 1]] >> 2 * k & 3) != 1;
    }
    const uint8_t *bits = r->blob + trits;
    size_t bit_bytes = (nonzero + 7) / 8, quarter = cols / 4, bit = 0;
    if (trits + bit_bytes + 4 * rows != r->size) return;
    r->made = uv_alloc((2 * quarter + 4) * rows + 8);
    r->lo = r->made + 2 * rows * quarter, r->hi = r->lo + 2 * rows;
    memcpy(r->made + 2 * rows * quarter, bits + bit_bytes, 4 * rows);
    for (size_t i = 0; i < rows; i++) {
        const uint8_t *t = r->blob + i * row_bytes;
        uint8_t *a = r->made + i * quarter, *b = r->made + (rows + i) * quarter;
        uint64_t hold_a = 0, hold_b = 0;
        int held = 0;
        for (size_t k = 0; k < row_bytes; k++) {
            uint8_t x = t[k];
            size_t at = bit >> 3;
            uint32_t window = bits[at] | (at + 1 < bit_bytes + 4 * rows ? (uint32_t)bits[at + 1] << 8 : 0);
            uint16_t code = sign_of[x], large = large_of[x][window >> (bit & 7) & 31];
            if (k + 1 < row_bytes || !tail) bit += nonzero_of[x];
            else {
                code &= keep, large &= keep;
                for (size_t n = 0; n < tail; n++) bit += (code >> 2 * n & 3) != 1;
            }
            hold_a |= (uint64_t)code << held, hold_b |= (uint64_t)large << held;
            held += k + 1 < row_bytes || !tail ? 10 : (int)(2 * tail);
            if (held >= 40) {
                memcpy(a, &hold_a, 5), memcpy(b, &hold_b, 5);
                a += 5, b += 5, hold_a >>= 40, hold_b >>= 40, held -= 40;
            }
        }
        memcpy(a, &hold_a, (size_t)(held + 7) / 8), memcpy(b, &hold_b, (size_t)(held + 7) / 8);
    }
    r->bad = false;
}

static void integers(Record *r) {
    int bits = atoi(r->kind + 3);
    size_t body = r->size - 2 * r->rows;
    r->bad = r->size < 2 * r->rows || (bits != 6 && bits != 8) || (bits == 8 ? body : body / 3 * 4) < r->total;
    if (r->bad) return;
    r->made = uv_alloc(r->total + 2 * r->rows);
    r->lo = r->made + r->total;
    memcpy(r->made + r->total, r->blob + body, 2 * r->rows);
    if (bits == 8) memcpy(r->made, r->blob, r->total);
    else
        for (size_t i = 0; i < r->total; i++) {
            const uint8_t *t = r->blob + i / 4 * 3;
            uint32_t packed = t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16;
            r->made[i] = (uint8_t)((int)(packed >> 6 * (i % 4) & 63) - 32);
        }
}

static void unpack(void *ctx, size_t i) {
    Container *c = ctx;
    Record *r = &c->records[i];
    r->blob = uv_alloc(r->size);
    if (uv_pread(c->fd, r->blob, r->size, r->at) != (ssize_t)r->size) r->bad = true;
    else if (!strcmp(r->kind, "five_value")) five_value(r);
    else if (!strncmp(r->kind, "int", 3)) integers(r);
    else r->bad = strcmp(r->kind, "fp16") != 0;
    if (r->made) free(r->blob), r->blob = NULL;
}

static void close_container(Container *c) {
    for (size_t i = 0; i < c->count; i++) free(c->records[i].made), free(c->records[i].blob);
    free(c->records);
    c->records = NULL, c->count = 0;
}

static char *read_text(const char *path, uv_error *err) {
    uv_stat st;
    int fd = uv_open(path, O_RDONLY | O_CLOEXEC, 0);
    char *text = NULL;
    if (fd >= 0 && !uv_stat_fd(fd, &st) && st.size < 1 << 26) {
        text = uv_alloc((size_t)st.size + 1);
        if (uv_pread(fd, text, (size_t)st.size, 0) != st.size) free(text), text = NULL;
    }
    if (!text) uv_fail(err, UV_ERR_MODEL, "%s: %s (os error %d)", path, strerror(errno), errno);
    if (fd >= 0) close(fd);
    return text;
}

static bool open_container(Container *c, const char *path, uv_error *err) {
    uv_stat st;
    uint64_t length = 0;
    c->fd = uv_open(path, O_RDONLY | O_CLOEXEC, 0);
    if (c->fd < 0 || uv_stat_fd(c->fd, &st) || uv_pread(c->fd, &length, 8, 0) < 0) {
        uv_fail(err, UV_ERR_MODEL, "%s: %s (os error %d)", path, strerror(errno), errno);
        if (c->fd >= 0) close(c->fd);
        return false;
    }
    size_t size = (size_t)st.size;
    char *json = NULL, format[64] = "";
    if (size > 8 && length <= size - 8 && length < 1 << 26) json = uv_alloc(length + 1);
    if (!json || uv_pread(c->fd, json, length, 8) != (ssize_t)length) {
        free(json), close(c->fd);
        return uv_fail(err, UV_ERR_MODEL, "container header is damaged");
    }
    const char *p = member(json, "format");
    if (p && skip(p) && skip(p) - p < 64) string(p, format);
    bool ok = !strcmp(format, "fermion-five-value-parakeet-v1") || uv_fail(err, UV_ERR_MODEL, "unexpected container format %s", format);
    size_t at = 8 + length, cap = 0;
    if (ok && !(p = member(json, "index"))) ok = uv_fail(err, UV_ERR_MODEL, "container has no index");
    for (p = ok ? first(p) : NULL; ok && p; p = next(p)) {
        if (c->count == cap) c->records = uv_grow(c->records, (cap = cap * 2 + 256) * sizeof(Record));
        Record *r = &c->records[c->count++];
        *r = (Record){.total = 1};
        const char *name = member(p, "n"), *k = member(p, "k"), *b = member(p, "b"), *end;
        if (!name || !k || !b || !(end = string(name, NULL)) || end - name > 90 || !(end = string(k, NULL)) || end - k > 15) {
            ok = uv_fail(err, UV_ERR_MODEL, "container index is damaged");
            break;
        }
        string(name, r->name), string(k, r->kind);
        r->size = strtoull(b, NULL, 10);
        for (const char *d = first(member(p, "shape")); d; d = next(d)) {
            size_t n = strtoull(d, NULL, 10);
            if (n > 1 << 24 || (n && r->total > (1 << 30) / n)) n = 0;
            if (!r->rows) r->rows = n;
            r->total *= n;
        }
        r->cols = r->rows ? r->total / r->rows : 0;
        r->at = (int64_t)at;
        if (r->size > size - at) ok = uv_fail(err, UV_ERR_MODEL, "%s: the container is cut off", path);
        else at += r->size;
    }
    free(json);
    if (ok && at != size) ok = uv_fail(err, UV_ERR_MODEL, "container has trailing bytes");
    if (ok) uv_apply(c->count, c, unpack);
    close(c->fd);
    if (!ok) return false;
    for (size_t i = 0; i < c->count; i++)
        if (c->records[i].bad) return uv_fail(err, UV_ERR_MODEL, "record %s: damaged or unsupported (%s)", c->records[i].name, c->records[i].kind);
    return true;
}

static Record *record(Container *c, const char *kind, const char *name, uv_error *err) {
    for (size_t i = 0; i < c->count; i++)
        if (!strcmp(c->records[i].name, name) && !strncmp(c->records[i].kind, kind, strlen(kind))) return &c->records[i];
    uv_fail(err, UV_ERR_MODEL, "model is missing tensor %s", name);
    return NULL;
}

/* Any plain tensor widened to 32-bit floats. */
static float *floats(Container *c, const char *name, size_t *count, uv_error *err) {
    Record *r = record(c, "", name, err);
    if (!r) return NULL;
    if (!strcmp(r->kind, "five_value")) return uv_fail(err, UV_ERR_MODEL, "%s is a five-value matrix, not a plain tensor", name), NULL;
    bool ints = r->lo != NULL;
    size_t n = ints ? r->total : r->size / 2;
    float *out = uv_alloc((n + 1) * sizeof(float));
    for (size_t i = 0; i < n; i++) {
        uint16_t bits;
        memcpy(&bits, ints ? r->lo + 2 * (i / r->cols) : r->blob + 2 * i, 2);
        out[i] = ints ? (float)(int8_t)r->made[i] * half(bits) : half(bits);
    }
    *count = n;
    return out;
}

/* ---- The engine ---- */

typedef struct Engine {
    char dir[UV_PATH];
    Container model;                        /* the libraries keep pointers into it until they are destroyed */
    uv_mel *mel;
    H encoder, decoder, gemms[LAYERS * MATRICES];
    float *weights, *bias;                  /* projector weights in blocks of WIDE outputs */
    char *config, **pieces;
    size_t piece_count;
    int32_t durations[DURATIONS];
    int users;                              /* under slot_lock; the slot itself counts as one */
} Engine;
#define WIDE 32

static const char *const MATRIX[MATRICES] = {
    "feed_forward1.linear1", "feed_forward1.linear2", "self_attn.q_proj", "self_attn.k_proj", "self_attn.v_proj", "self_attn.o_proj",
    "self_attn.relative_k_proj", "conv.pointwise_conv1", "conv.pointwise_conv2", "feed_forward2.linear1", "feed_forward2.linear2",
};
static const char *const VECTOR[VECTORS] = {
    "norm_feed_forward1.weight", "norm_feed_forward1.bias", "norm_self_att.weight", "norm_self_att.bias", "norm_conv.weight", "norm_conv.bias",
    "norm_feed_forward2.weight", "norm_feed_forward2.bias", "norm_out.weight", "norm_out.bias", "self_attn.bias_u", "self_attn.bias_v",
    "conv.depthwise_conv.weight", "conv.norm.weight", "conv.norm.bias", "conv.norm.running_mean", "conv.norm.running_var",
};
static const char *const SUBSAMPLING[12] = {
    "layers.0.weight", "layers.0.bias", "layers.2.weight", "layers.2.bias", "layers.3.weight", "layers.3.bias",
    "layers.5.weight", "layers.5.bias", "layers.6.weight", "layers.6.bias", "linear.weight", "linear.bias",
};

static void destroy(Engine *e) {
    if (e->decoder) api.tdt_destroy(e->decoder);
    if (e->encoder) api.enc_destroy(e->encoder);
    for (int i = 0; i < LAYERS * MATRICES; i++)
        if (e->gemms[i]) api.cpu_destroy(e->gemms[i]);
    close_container(&e->model);
    uv_mel_free(e->mel);
    free(e->weights), free(e->bias), free(e->pieces), free(e->config);
    free(e);
#ifdef __APPLE__
    malloc_zone_pressure_relief(NULL, 0);
#elif defined(__GLIBC__)
    malloc_trim(0);
#endif
}

static bool load_vocabulary(Engine *e, uv_error *err) {
    char path[UV_PATH];
    snprintf(path, sizeof path, "%s/config.json", e->dir);
    char *json = read_text(path, err);
    if (!json) return false;
    const char *list = member(json, "vocabulary");
    if (!list || *list != '[') list = member(member(json, "joint"), "vocabulary");
    const char *end = list && *list == '[' ? skip(list) : NULL;
    if (end) {
        size_t cap = 0;
        char *to = e->config = uv_alloc((size_t)(end - list) + 1);   /* the pieces, one after the other */
        for (const char *p = first(list); p; p = next(p)) {
            if (e->piece_count == cap) e->pieces = uv_grow(e->pieces, (cap = cap * 2 + 1024) * sizeof(char *));
            e->pieces[e->piece_count++] = to;
            if (*p == '"') string(p, to);
            else *to = 0;
            to += strlen(to) + 1;
        }
    }
    free(json);
    return e->piece_count ? true : uv_fail(err, UV_ERR_MODEL, "config.json has no vocabulary");
}

static bool load_projector(Engine *e, uv_error *err) {
    size_t n = 0, m = 0;
    float *w = floats(&e->model, "encoder_projector.weight", &n, err);
    e->bias = w ? floats(&e->model, "encoder_projector.bias", &m, err) : NULL;
    bool ok = w && e->bias && ((n == PROJ * D_MODEL && m == PROJ) || uv_fail(err, UV_ERR_MODEL, "the projector has the wrong size"));
    if (ok) {
        e->weights = uv_alloc(PROJ * D_MODEL * sizeof(float));
        for (size_t o = 0; o < PROJ; o++)
            for (size_t i = 0; i < D_MODEL; i++) e->weights[(o / WIDE * D_MODEL + i) * WIDE + o % WIDE] = w[o * D_MODEL + i];
    }
    free(w);
    return ok;
}

/* Packing one matrix takes about 15 ms and touches nothing but its own handle (checked in the machine code of the pinned
 * library: apart from the handle there is only a CPU feature flag, which the first call fills), so all but the first are
 * packed side by side. */
typedef struct { Engine *engine; Record *records[LAYERS * MATRICES]; } Packing;
static void pack(void *ctx, size_t i) {
    Record *r = ((Packing *)ctx)->records[i];
    H h = api.cpu_create((int32_t)r->rows, (int32_t)r->cols, r->made, r->made + r->rows * r->cols / 4, r->lo, r->hi, 0);
    if (h) api.cpu_enable_onedot(h);
    ((Packing *)ctx)->engine->gemms[i] = h;
}
enum { PACKERS = 6 };                       /* each needs some 15 MB for its work */
static void pack_rest(void *ctx, size_t worker) {
    for (size_t i = worker + 1; i < LAYERS * MATRICES; i += PACKERS) pack(ctx, i);
}

static bool load_matrices(Engine *e, uv_error *err) {
    Packing p = {.engine = e};
    char name[128];
    for (int i = 0; i < LAYERS * MATRICES; i++) {
        snprintf(name, sizeof name, "encoder.layers.%d.%s", i / MATRICES, MATRIX[i % MATRICES]);
        if (!(p.records[i] = record(&e->model, "five_value", name, err))) return false;
    }
    pack(&p, 0);
    uv_apply(PACKERS, &p, pack_rest);
    for (int i = 0; i < LAYERS * MATRICES; i++)
        if (!e->gemms[i]) return uv_fail(err, UV_ERR_NATIVE, "phonon2_cpu_create failed for %s", p.records[i]->name);
    return true;
}

static bool load_encoder(Engine *e, uv_error *err) {
    char name[128];
    float *t[13] = {0};
    size_t n;
    bool ok = (e->encoder = api.enc_create(LAYERS, D_MODEL, FF_DIM, HEADS, KERNEL, UV_MELS, SUB_CHANNELS)) || uv_fail(err, UV_ERR_NATIVE, "phonon2_enc_create failed");
    /* The encoder copies these tensors, so they can go after each call. */
    for (int i = 0; ok && i < 12; i++) {
        snprintf(name, sizeof name, "encoder.subsampling.%s", SUBSAMPLING[i]);
        ok = (t[i] = floats(&e->model, name, &n, err)) != NULL;
    }
    if (ok) {
        t[12] = uv_alloc(D_MODEL / 2 * sizeof(float));   /* rotary inverse frequencies */
        for (int i = 0; i < D_MODEL / 2; i++) t[12][i] = (float)(1.0 / pow(10000.0, (double)(2 * i) / (double)D_MODEL));
        int rc = api.enc_set_subsampling(e->encoder, t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10], t[11], t[12]);
        ok = !rc || uv_fail(err, UV_ERR_NATIVE, "phonon2_enc_set_subsampling rc=%d", rc);
    }
    for (int i = 0; i < 13; i++) free(t[i]);
    for (int layer = 0; ok && layer < LAYERS; layer++) {
        float *v[VECTORS] = {0};
        for (int i = 0; ok && i < VECTORS; i++) {
            snprintf(name, sizeof name, "encoder.layers.%d.%s", layer, VECTOR[i]);
            ok = (v[i] = floats(&e->model, name, &n, err)) != NULL;
        }
        if (ok) {
            int rc = api.enc_set_layer(e->encoder, layer, &e->gemms[layer * MATRICES], (const void *const *)v);
            ok = !rc || uv_fail(err, UV_ERR_NATIVE, "phonon2_enc_set_layer(%d) rc=%d", layer, rc);
        }
        for (int i = 0; i < VECTORS; i++) free(v[i]);
    }
    return ok;
}

static bool load_decoder(Engine *e, uv_error *err) {
    static const char *const TABLE[7] = {"decoder.embedding.weight", "decoder.lstm.weight_ih_l0", "decoder.lstm.weight_hh_l0", "decoder.lstm.weight_ih_l1", "decoder.lstm.weight_hh_l1", "decoder.decoder_projector.weight", "joint.head.weight"};
    static const char *const BIAS[7] = {NULL, "decoder.lstm.bias_ih_l0", "decoder.lstm.bias_hh_l0", "decoder.lstm.bias_ih_l1", "decoder.lstm.bias_hh_l1", "decoder.decoder_projector.bias", "joint.head.bias"};
    Record *t[7], *b[7] = {0};
    for (int i = 0; i < 7; i++)
        if (!(t[i] = record(&e->model, "int", TABLE[i], err)) || (BIAS[i] && !(b[i] = record(&e->model, "fp16", BIAS[i], err)))) return false;
    for (int i = 0; i < DURATIONS; i++) e->durations[i] = i;
#define TABLE_AND_BIAS(i) t[i]->made, t[i]->lo, b[i]->blob
    e->decoder = api.tdt_create((int32_t)t[0]->rows, (int32_t)t[0]->cols, (int32_t)t[2]->cols, (int32_t)t[6]->rows, DURATIONS, e->durations, BLANK, MAX_SYMBOLS,
                                t[0]->made, t[0]->lo, TABLE_AND_BIAS(1), TABLE_AND_BIAS(2), TABLE_AND_BIAS(3), TABLE_AND_BIAS(4), TABLE_AND_BIAS(5), TABLE_AND_BIAS(6));
    return e->decoder || uv_fail(err, UV_ERR_NATIVE, "phonon2_tdt_create failed");
}

static Engine *load(const char *model_dir, uv_error *err) {
    char path[UV_PATH];
    if (!load_api(err)) return NULL;
    Engine *e = uv_alloc(sizeof *e);
    strlcpy(e->dir, model_dir, sizeof e->dir);
    snprintf(path, sizeof path, "%s/model.fermion", model_dir);
    if (open_container(&e->model, path, err) && load_vocabulary(e, err) && load_projector(e, err) && load_matrices(e, err) && load_encoder(e, err) && load_decoder(e, err)) {
        /* Kept from here on: what the libraries point into. */
        for (size_t i = 0; i < e->model.count; i++)
            if (!strncmp(e->model.records[i].name, "encoder", 7)) free(e->model.records[i].blob), e->model.records[i].blob = NULL;
        e->mel = uv_mel_new();
        e->users = 1;
        return e;
    }
    destroy(e);
    return NULL;
}

static void project(const Engine *e, const float *in, float *out) {
    for (size_t block = 0; block < PROJ; block += WIDE) {
        const float *w = e->weights + block * D_MODEL;
        float sum[WIDE];
        for (int o = 0; o < WIDE; o++) sum[o] = -0.0f;
        for (size_t i = 0; i < D_MODEL; i++, w += WIDE)
            for (int o = 0; o < WIDE; o++) sum[o] += w[o] * in[i];
        for (int o = 0; o < WIDE; o++) out[block + (size_t)o] = e->bias[block + (size_t)o] + sum[o];
    }
}

/* One stretch of up to about 35 s. The text is trimmed; "" when nothing was recognised. */
static char *decode_audio(Engine *e, const float *wave, size_t count, uv_error *err) {
    size_t frames;
    float *features = uv_mel_run(e->mel, wave, count, &frames);
    int32_t t = api.enc_out_len(e->encoder, (int32_t)frames);
    if (t <= 0) {
        free(features);
        return uv_alloc(1);
    }
    float *encoded = uv_alloc((size_t)t * D_MODEL * sizeof(float)), *projected = NULL;
    int32_t *ids = NULL, cap = 12 * t > 64 ? 12 * t : 64, n = api.enc_forward(e->encoder, features, (int32_t)frames, encoded);
    char *text = NULL;
    free(features);
    if (n) uv_fail(err, UV_ERR_NATIVE, "phonon2_enc_forward rc=%d", n);
    else {
        projected = uv_alloc((size_t)t * PROJ * sizeof(float));
        ids = uv_alloc((size_t)cap * sizeof(int32_t));
        for (size_t i = 0; i < (size_t)t; i++) project(e, encoded + i * D_MODEL, projected + i * PROJ);
        n = api.tdt_decode(e->decoder, projected, t, ids, cap);
        if (n < 0 || n > cap) uv_fail(err, UV_ERR_NATIVE, "phonon2_tdt_decode rc=%d", n);
        else {
            size_t length = 1;
            for (int32_t i = 0; i < n; i++) length += ids[i] >= 0 && (size_t)ids[i] < e->piece_count ? strlen(e->pieces[ids[i]]) : 0;
            char *to = text = uv_alloc(length);
            for (int32_t i = 0; i < n; i++) {
                if (ids[i] < 0 || (size_t)ids[i] >= e->piece_count) continue;
                const char *p = e->pieces[ids[i]];
                size_t size = strlen(p);
                if ((size >= 4 && !strncmp(p, "<|", 2) && !strcmp(p + size - 2, "|>")) || !strcmp(p, "<unk>") || !strcmp(p, "<pad>")) continue;
                while (*p)
                    if (!strncmp(p, "\xe2\x96\x81", 3)) *to++ = ' ', p += 3;   /* U+2581 begins a word */
                    else *to++ = *p++;
            }
            while (to > text && strchr(" \t\r\n\v\f", to[-1])) to--;
            *to = 0;
            size_t lead = strspn(text, " \t\r\n\v\f");
            memmove(text, text + lead, (size_t)(to - text) - lead + 1);
        }
    }
    free(encoded), free(projected), free(ids);
    return text;
}

/* ---- Windows ---- */

#define SR 16000u
#define SINGLE_MAX (35 * SR)
#define BLOCK (SR / 20)                     /* 50 ms */

size_t uv_plan(const float *audio, size_t n, size_t **ends) {
    size_t count = 0, blocks = (n + BLOCK - 1) / BLOCK, start = 0;
    *ends = uv_alloc((n / (25 * SR) + 2) * sizeof(size_t));
    float *rms = NULL;
    if (n > SINGLE_MAX) {
        rms = uv_alloc(blocks * sizeof(float));
        for (size_t b = 0; b < blocks; b++) {
            float sum = 0;
            for (size_t i = b * BLOCK, end = i + BLOCK < n ? i + BLOCK : n; i < end; i++) sum += audio[i] * audio[i];
            rms[b] = sqrtf(sum / (float)BLOCK);
        }
    }
    while (n - start > SINGLE_MAX) {
        /* Cut 25 to 35 s on, in the middle of the longest pause; of equal ones, the nearest to 30 s. */
        size_t lo = start + 25 * SR, hi = start + 35 * SR, target = start + 30 * SR, cut = target;
        size_t b0 = (lo + BLOCK - 1) / BLOCK, b1 = hi / BLOCK < blocks ? hi / BLOCK : blocks, best = 0, best_far = 0;
        float peak = 0;
        for (size_t b = start / BLOCK; b < b1; b++) peak = fmaxf(peak, rms[b]);
        float gate = fmaxf(0.004f, 0.18f * peak);
        for (size_t i = b0; i < b1;) {
            if (!(rms[i] <= gate)) {
                i++;
                continue;
            }
            size_t j = i;
            while (j < b1 && rms[j] <= gate) j++;
            size_t mid = (i + j) * BLOCK / 2, far = mid > target ? mid - target : target - mid;
            if (j - i > best || (j - i == best && (far < best_far || (far == best_far && mid > cut)))) best = j - i, best_far = far, cut = mid;
            i = j;
        }
        if (cut > hi) cut = hi;
        if (cut > n) cut = n;
        if (cut < lo) cut = lo;
        (*ends)[count++] = start = cut;
    }
    (*ends)[count++] = n;
    free(rms);
    return count;
}

static float peak_of(const float *x, size_t n) {
    float peak = 0;
    for (size_t i = 0; i < n; i++) peak = fabsf(x[i]) > peak ? fabsf(x[i]) : peak;
    return peak;
}

/* The decoder can drop a whole utterance when speech runs right up to the first or last frame, so a window with sound and no
 * text is tried again with silence around it. */
static char *decode_window(Engine *e, const float *wave, size_t n, uv_error *err) {
    static const size_t pad_ms[2][2] = {{0, 1000}, {300, 1000}};
    char *text = decode_audio(e, wave, n, err);
    for (int i = 0; i < 2 && text && !*text; i++) {
        size_t head = pad_ms[i][0] * SR / 1000, tail = pad_ms[i][1] * SR / 1000;
        float *padded = uv_alloc((head + n + tail) * sizeof(float));
        memcpy(padded + head, wave, n * sizeof(float));
        free(text);
        text = decode_audio(e, padded, head + n + tail, err);
        free(padded);
    }
    return text;
}

/* ---- What the app calls ---- */

static Engine *slot;
static pthread_mutex_t cancel_lock = PTHREAD_MUTEX_INITIALIZER;
static char **cancelled;
static size_t cancelled_count;

void uv_speech_cancel(const char *id) {
    if (!id) return;
    pthread_mutex_lock(&cancel_lock);
    size_t i = 0;
    while (i < cancelled_count && strcmp(cancelled[i], id)) i++;
    if (i == cancelled_count) {
        cancelled = uv_grow(cancelled, ++cancelled_count * sizeof(char *));
        cancelled[i] = strdup(id);
    }
    pthread_mutex_unlock(&cancel_lock);
}

bool uv_is_cancelled(const char *id, bool forget) {
    if (!id) return false;
    pthread_mutex_lock(&cancel_lock);
    size_t i = 0;
    while (i < cancelled_count && strcmp(cancelled[i], id)) i++;
    bool found = i < cancelled_count;
    if (found && forget) {
        free(cancelled[i]);
        cancelled[i] = cancelled[--cancelled_count];
    }
    pthread_mutex_unlock(&cancel_lock);
    return found;
}

bool uv_speech_installed(const char *models_dir) {
    char path[UV_PATH];
    uv_stat st;
    snprintf(path, sizeof path, "%s/phonon-2/model.fermion", models_dir);
    if (uv_stat_path(path, true, &st) || st.size != MODEL_BYTES) return false;
    snprintf(path, sizeof path, "%s/phonon-2/config.json", models_dir);
    return !uv_stat_path(path, true, &st) && st.file;
}

static void release(Engine *e) {
    pthread_mutex_lock(&slot_lock);
    bool last = !--e->users;
    pthread_mutex_unlock(&slot_lock);
    if (last) destroy(e);
}

/* The engine of this folder, loaded if need be, for the caller to release. */
static Engine *engine_for(const char *models_dir, uv_error *err) {
    char dir[UV_PATH];
    snprintf(dir, sizeof dir, "%s/phonon-2", models_dir);
    pthread_mutex_lock(&slot_lock);
    Engine *e = slot, *old = NULL;
    if (!e || strcmp(e->dir, dir)) {
        if (!uv_speech_installed(models_dir)) e = NULL, uv_fail(err, UV_ERR_MODEL, "Phonon-2 is not downloaded (%s is missing)", dir);
        else if ((e = load(dir, err))) old = slot, slot = e;
    }
    if (e) e->users++;
    bool last = old && !--old->users;
    pthread_mutex_unlock(&slot_lock);
    if (last) destroy(old);
    return e;
}

bool uv_speech_prepare(const char *models_dir, uv_error *err) {
    Engine *e = engine_for(models_dir, err);
    if (e) release(e);
    return e != NULL;
}

void uv_speech_unload(void) {
    pthread_mutex_lock(&slot_lock);
    Engine *e = slot;
    slot = NULL;
    pthread_mutex_unlock(&slot_lock);
    if (e) release(e);
}

float *uv_read_audio(const char *path, size_t *count, uv_error *err) {
    int16_t *samples;
    uv_error why;
    if (!uv_decode_samples(path, &samples, count, &why)) return uv_fail(err, UV_ERR_AUDIO, "%s", why.text), NULL;
    float *audio = uv_alloc(*count * sizeof(float));
    for (size_t i = 0; i < *count; i++) audio[i] = (float)samples[i] / 32768.0f;
    free(samples);
    return audio;
}

static char *transcribe(const char *models_dir, const char *path, const char *id, uv_error *err) {
    size_t count, *ends, length = 0;
    if (uv_is_cancelled(id, false)) return uv_fail(err, UV_ERR_CANCELLED, "transcription cancelled"), NULL;
    float *audio = uv_read_audio(path, &count, err);
    if (!audio) return NULL;
    Engine *e = NULL;
    if (peak_of(audio, count) < SILENCE) uv_fail(err, UV_ERR_AUDIO, "%s: no speech: the audio is silent (peak below -80 dBFS)", path);
    else e = engine_for(models_dir, err);
    if (!e) {
        free(audio);
        return NULL;
    }
    size_t windows = uv_plan(audio, count, &ends), start = 0;
    char *text = uv_alloc(1);
    bool ok = true;
    pthread_mutex_lock(&running);
    for (size_t i = 0; ok && i < windows; start = ends[i++]) {
        if (uv_is_cancelled(id, false)) {
            ok = uv_fail(err, UV_ERR_CANCELLED, "transcription cancelled");
            break;
        }
        if (peak_of(audio + start, ends[i] - start) < SILENCE) continue;
        char *part = decode_window(e, audio + start, ends[i] - start, err);
        ok = part != NULL;
        if (ok && *part) {
            size_t size = strlen(part);
            text = uv_grow(text, length + size + 2);
            if (length) text[length++] = ' ';
            memcpy(text + length, part, size + 1);
            length += size;
        }
        free(part);
    }
    pthread_mutex_unlock(&running);
    release(e);
    free(audio), free(ends);
    if (ok && !*text) ok = uv_fail(err, UV_ERR_AUDIO, "%s: no speech was recognised, including after edge-padding retries", path);
    if (ok) return text;
    free(text);
    return NULL;
}

char *uv_transcribe(const char *models_dir, const char *path, const char *id, uv_error *err) {
    char *text = transcribe(models_dir, path, id, err);
    uv_is_cancelled(id, true);   /* a request ends with the run it was for */
    return text;
}

char *uv_explain_empty(const char *path) {
    size_t count;
    uv_error err;
    float *audio = uv_read_audio(path, &count, &err);
    if (!audio) return strdup(err.text + strlen("Phonon-2 audio: "));
    double seconds = (double)((float)count / 16000.0f);
    float peak = peak_of(audio, count);
    free(audio);
    char text[200];
    if (peak < SILENCE) snprintf(text, sizeof text, "the audio is silent (%.2fs, peak below -80 dBFS)", seconds);
    else snprintf(text, sizeof text, "no speech was recognised in %.2fs of audio (peak %.1f dBFS), including after retrying with silence padded around it", seconds, (double)(20.0f * log10f(peak)));
    return strdup(text);
}
