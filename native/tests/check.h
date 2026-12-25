#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static int checks, failures, tests;
#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; fprintf(stderr, "FAIL %s:%d %s: ", __FILE__, __LINE__, #ok); fprintf(stderr, "" __VA_ARGS__); fputc('\n', stderr); } } while (0)
#define SAYS(err, want) CHECK(strstr((err).text, want), "got \"%s\"", (err).text)
#define TEST(name) do { tests++; name(); } while (0)
/* A new folder for the files of a test. */
static inline void temp_dir(char *out, size_t size, const char *name) {
    char base[600];
    uv_temp_dir(base, sizeof base);
    size_t n = strlen(base);
    while (n > 1 && (base[n - 1] == '/' || base[n - 1] == '\\')) base[--n] = 0;
    snprintf(out, size, "%s/uv-%s-XXXXXX", base, name);
    if (!mkdtemp(out)) perror(out), exit(2);
}
/* Mode 0600 or 0700. Windows has no such modes. */
static inline bool only_mine(const char *path) {
    struct stat st;
#ifdef _WIN32
    return !stat(path, &st);
#else
    return !stat(path, &st) && (st.st_mode & 0077) == 0;
#endif
}
#if defined __SANITIZE_ADDRESS__ || defined __SANITIZE_THREAD__
#define SANITIZED 1
#elif defined __has_feature
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define SANITIZED 1
#endif
#endif
static inline int report(const char *suite) { printf("%s: %d tests, %d checks, %d failed\n", suite, tests, checks, failures); return failures != 0; }
