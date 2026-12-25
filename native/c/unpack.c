/* Unpacks the downloaded speech model: a tar of a few flat files, compressed with zstd. */
#include "uv_internal.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#define ZSTDLIB_VISIBLE UV_HIDDEN
#define ZSTDERRORLIB_VISIBLE UV_HIDDEN
#include "../vendor/zstd/zstddeclib.c"
#pragma clang diagnostic pop

typedef struct { int fd; ZSTD_DStream *z; uint8_t *in; size_t in_cap; ZSTD_inBuffer from; size_t frame; bool ended; } Unzip;

/* Fills `out`; fewer bytes only at the end of the archive. -1 on failure. */
static ssize_t more(Unzip *u, void *out, size_t want, uv_error *err) {
    ZSTD_outBuffer to = {out, want, 0};
    while (to.pos < want) {
        if (u->from.pos == u->from.size && !u->ended) {
            ssize_t n = read(u->fd, u->in, u->in_cap);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) return uv_fail(err, UV_ERR_DOWNLOAD, "read archive: %s (os error %d)", strerror(errno), errno), -1;
            u->from = (ZSTD_inBuffer){u->in, (size_t)n, 0}, u->ended = !n;
        }
        size_t before = to.pos, taken = u->from.pos, rc = ZSTD_decompressStream(u->z, &to, &u->from);
        if (ZSTD_isError(rc)) return uv_fail(err, UV_ERR_DOWNLOAD, "zstd: %s", ZSTD_getErrorName(rc)), -1;
        if (u->from.pos > taken || to.pos > before) u->frame = rc;       /* without data it asks for the next frame */
        if (u->ended && to.pos == before) {
            if (u->frame) return uv_fail(err, UV_ERR_DOWNLOAD, "zstd: incomplete frame"), -1;
            break;
        }
    }
    return (ssize_t)to.pos;
}

/* Octal digits, with blanks or a zero byte around. */
static bool octal(const uint8_t *p, size_t n, uint64_t *value) {
    size_t i = 0, digits = 0;
    for (*value = 0; i < n && p[i] == ' '; i++) {}
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++, digits++) *value = *value * 8 + (p[i] - '0');
    return digits && (i == n || !p[i] || p[i] == ' ');
}

static bool copy(Unzip *u, int fd, const char *name, uint64_t left, uint8_t *block, size_t cap, uv_error *err) {
    while (left) {
        size_t want = left < cap ? (size_t)left : cap;
        ssize_t n = more(u, block, want, err);
        if (n < 0) return false;
        if ((size_t)n < want) return uv_fail(err, UV_ERR_DOWNLOAD, "unpack %s: the archive ends early", name);
        for (ssize_t at = 0; fd >= 0 && at < n;) {
            ssize_t wrote = write(fd, block + at, (size_t)(n - at));
            if (wrote < 0 && errno == EINTR) continue;
            if (wrote <= 0) return uv_fail(err, UV_ERR_DOWNLOAD, "unpack %s: %s (os error %d)", name, strerror(errno), errno);
            at += wrote;
        }
        left -= (uint64_t)n;
    }
    return true;
}

static bool entries(Unzip *u, const char *dir, const char *const *names, uint8_t *block, size_t cap, uv_error *err) {
    for (;;) {
        uint8_t h[512];
        ssize_t n = more(u, h, sizeof h, err);
        if (n < 0) return false;
        size_t zeros = 0;
        while (zeros < (size_t)n && !h[zeros]) zeros++;
        if (!n || zeros == sizeof h) return true;                       /* the end mark */
        uint64_t sum = 0, wanted, size;
        for (size_t i = 0; i < sizeof h && n == sizeof h; i++) sum += i >= 148 && i < 156 ? ' ' : h[i];
        if (n < (ssize_t)sizeof h || !octal(h + 148, 8, &wanted) || wanted != sum || !octal(h + 124, 12, &size)) return uv_fail(err, UV_ERR_DOWNLOAD, "tar entry: damaged header");
        char name[101], path[2048];
        memcpy(name, h, 100), name[100] = 0;
        char type = (char)h[156];
        bool note = type == 'x' || type == 'g';                         /* pax: times and owners, not needed */
        const char *const *known = names;
        while (*known && strcmp(*known, name)) known++;
        bool prefixed = !memcmp(h + 257, "ustar\0", 6) && h[345];
        if (!note && (!*known || prefixed || (type != '0' && type))) return uv_fail(err, UV_ERR_DOWNLOAD, "unexpected archive member %s%s", prefixed ? "in a folder: " : "", name);
        int fd = -1;
        if (!note) {
            if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, name) >= sizeof path) return uv_fail(err, UV_ERR_DOWNLOAD, "unpack %s: path too long", name);
            unlink(path);
            if ((fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)) < 0) return uv_fail(err, UV_ERR_DOWNLOAD, "unpack %s: %s (os error %d)", name, strerror(errno), errno);
        }
        bool ok = copy(u, fd, name, size, block, cap, err);
        if (fd >= 0 && close(fd) && ok) ok = uv_fail(err, UV_ERR_DOWNLOAD, "unpack %s: %s (os error %d)", name, strerror(errno), errno);
        if (!ok || !copy(u, -1, name, (512 - size % 512) % 512, block, cap, err)) return false;
    }
}

bool uv_unpack(const char *archive, const char *dir, const char *const *names, uv_error *err) {
    Unzip u = {.fd = open(archive, O_RDONLY | O_CLOEXEC)};
    if (u.fd < 0) return uv_fail(err, UV_ERR_DOWNLOAD, "open %s: %s (os error %d)", archive, strerror(errno), errno);
    size_t cap = 1 << 18;
    u.z = ZSTD_createDStream(), u.in_cap = ZSTD_DStreamInSize(), u.in = uv_alloc(u.in_cap);
    uint8_t *block = uv_alloc(cap);
    bool ok = u.z ? entries(&u, dir, names, block, cap, err) : uv_fail(err, UV_ERR_DOWNLOAD, "zstd: out of memory");
    ZSTD_freeDStream(u.z), free(u.in), free(block), close(u.fd);
    return ok;
}
