/* c/unpack.c on archives made here: tar by hand, compressed as raw zstd blocks. */
#include "../c/uv_internal.h"
#include "check.h"
#include <fcntl.h>

static uint8_t tar[1 << 20];
static size_t tar_len;
static char dir[256], archive[300];
static const char *const NAMES[] = {"model.fermion", "config.json", NULL};

static void member(const char *name, char type, const void *data, size_t n) {
    uint8_t *h = tar + tar_len;
    memset(h, 0, 512);
    strncpy((char *)h, name, 100);
    snprintf((char *)h + 100, 8, "%07o", 0644), snprintf((char *)h + 124, 12, "%011zo", n), h[156] = (uint8_t)type;
    memcpy(h + 257, "ustar\0" "00", 8), memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (int i = 0; i < 512; i++) sum += h[i];
    snprintf((char *)h + 148, 8, "%06o", sum);
    memcpy(h + 512, data, n), memset(h + 512 + n, 0, 512);
    tar_len += 512 + (n + 511) / 512 * 512;
}
static void done_tar(void) { memset(tar + tar_len, 0, 1024), tar_len += 1024; }
/* One frame of raw blocks, cut to `keep` bytes. */
static void save(size_t keep) {
    FILE *f = fopen(archive, "wb");
    uint8_t head[6] = {0x28, 0xb5, 0x2f, 0xfd, 0, 0x50};      /* window of 1 MB */
    size_t left = keep, at = 0;
#define OUT(p, n) do { size_t w = (n) < left ? (n) : left; fwrite(p, 1, w, f), left -= w; } while (0)
    OUT(head, 6);
    while (at < tar_len) {
        size_t n = tar_len - at < 100000 ? tar_len - at : 100000;
        uint32_t b = (uint32_t)n << 3 | (at + n == tar_len);
        OUT(&b, 3); OUT(tar + at, n);
        at += n;
    }
    fclose(f);
}
static bool holds(const char *name, const void *p, size_t n) {
    char path[600]; struct stat st;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    if (stat(path, &st) || (st.st_mode & 0777) != 0600 || (size_t)st.st_size != n) return false;
    uint8_t *b = malloc(n + 1);
    FILE *f = fopen(path, "rb");
    bool same = fread(b, 1, n, f) == n && !memcmp(b, p, n);
    fclose(f), free(b);
    return same;
}
static void refuses(const char *why, size_t keep) {
    uv_error err = {0};
    save(keep);
    CHECK(!uv_unpack(archive, dir, NAMES, &err));
    CHECK(err.code == UV_ERR_DOWNLOAD);
    SAYS(err, why);
}

static uint8_t big[300000];
static void unpacks(void) {
    for (size_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)(i * 7 + i / 251);
    tar_len = 0, member("pax", 'x', "11 mtime=1\n", 11), member("model.fermion", '0', big, sizeof big), member("config.json", '0', "{}", 2), done_tar();
    save(SIZE_MAX);
    uv_error err = {0};
    CHECK(uv_unpack(archive, dir, NAMES, &err), "%s", err.text);
    CHECK(holds("model.fermion", big, sizeof big) && holds("config.json", "{}", 2));
    CHECK(uv_unpack(archive, dir, NAMES, &err));              /* again, over the old files */
}
static void refuses_other_members(void) {
    static const struct { const char *name; char type; } bad[] = {{"../escape", '0'}, {"/tmp/x", '0'}, {"a/config.json", '0'}, {"config.json", '2'}, {"model.fermion", '5'}, {"other", '0'}};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) tar_len = 0, member(bad[i].name, bad[i].type, "x", 1), done_tar(), refuses("unexpected archive member", SIZE_MAX);
}
static void refuses_damage(void) {
    tar_len = 0, member("model.fermion", '0', big, sizeof big), done_tar();
    refuses("zstd: incomplete frame", 150000);
    refuses("zstd: ", 3);
    tar[0] = 'X';
    refuses("damaged header", SIZE_MAX);
    tar[0] = 'm', tar_len = 5000;
    refuses("ends early", SIZE_MAX);
    uv_error err = {0};
    unlink(archive);
    CHECK(!uv_unpack(archive, dir, NAMES, &err));
    SAYS(err, "No such file");
}

int main(void) {
    snprintf(dir, sizeof dir, "%s/uv-unpack-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(dir)) return 1;
    snprintf(archive, sizeof archive, "%s/a.tar.zst", dir);
    TEST(unpacks); TEST(refuses_other_members); TEST(refuses_damage);
    char path[600];
    for (int i = 0; NAMES[i]; i++) snprintf(path, sizeof path, "%s/%s", dir, NAMES[i]), unlink(path);
    unlink(archive), rmdir(dir);
    return report("unpack");
}
