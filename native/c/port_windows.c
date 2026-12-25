/* port.h on Windows. Threads are those of winpthreads, which comes with the compiler. */
#define _CRT_RAND_S
#include "uv_internal.h"
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#include <windows.h>

/* UTF-16 of a UTF-8 text; free it. NULL and errno where it is not UTF-8. */
static wchar_t *wide(const char *text) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    if (n <= 0) return errno = EILSEQ, NULL;
    wchar_t *w = uv_alloc((size_t)n * sizeof *w);
    MultiByteToWideChar(CP_UTF8, 0, text, -1, w, n);
    return w;
}
static bool narrow(const wchar_t *w, char *out, size_t size) { return WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)size, NULL, NULL) > 0; }
static int no_errno(DWORD code) {
    errno = code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? ENOENT : code == ERROR_ACCESS_DENIED || code == ERROR_SHARING_VIOLATION ? EACCES : code == ERROR_DISK_FULL ? ENOSPC : EIO;
    return -1;
}

int uv_open(const char *path, int flags, int mode) {
    uv_stat st;
    if (flags & O_NOFOLLOW && !uv_stat_path(path, false, &st) && st.link) return errno = ELOOP, -1;
    wchar_t *w = wide(path);
    int fd = w ? _wopen(w, (flags & ~O_NOFOLLOW) | O_BINARY, mode ? _S_IREAD | _S_IWRITE : 0) : -1;
    free(w);
    return fd;
}
ssize_t uv_pread(int fd, void *to, size_t n, int64_t at) {
    OVERLAPPED where = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)((uint64_t)at >> 32)};
    DWORD got = 0;
    size_t done = 0;
    while (done < n && ReadFile((HANDLE)_get_osfhandle(fd), (char *)to + done, n - done < 1 << 30 ? (DWORD)(n - done) : 1 << 30, &got, &where) && got) {
        done += got;
        uint64_t next = (uint64_t)at + done;
        where.Offset = (DWORD)next, where.OffsetHigh = (DWORD)(next >> 32);
    }
    if (done || !n) return (ssize_t)done;
    DWORD code = got ? 0 : GetLastError();
    return code == ERROR_HANDLE_EOF || code == ERROR_SUCCESS ? 0 : no_errno(code);
}
ssize_t uv_pwrite(int fd, const void *from, size_t n, int64_t at) {
    OVERLAPPED where = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)((uint64_t)at >> 32)};
    DWORD done = 0;
    return WriteFile((HANDLE)_get_osfhandle(fd), from, (DWORD)n, &done, &where) ? (ssize_t)done : no_errno(GetLastError());
}
int uv_stat_path(const char *path, bool follow, uv_stat *st) {
    struct _stat64 s;
    wchar_t *w = wide(path);
    if (!w) return -1;
    DWORD attributes = GetFileAttributesW(w);
    int rc = attributes == INVALID_FILE_ATTRIBUTES ? no_errno(GetLastError()) : 0;
    bool link = !rc && !follow && attributes & FILE_ATTRIBUTE_REPARSE_POINT;
    if (link) *st = (uv_stat){.link = true};
    else if (!rc && attributes & FILE_ATTRIBUTE_DIRECTORY) *st = (uv_stat){.dir = true};
    else if (!rc && !(rc = _wstat64(w, &s))) *st = (uv_stat){.size = s.st_size, .file = (s.st_mode & _S_IFMT) == _S_IFREG};
    free(w);
    return rc;
}
int uv_stat_fd(int fd, uv_stat *st) {
    struct _stat64 s;
    int rc = _fstat64(fd, &s);
    if (!rc) *st = (uv_stat){.size = s.st_size, .file = (s.st_mode & _S_IFMT) == _S_IFREG, .dir = (s.st_mode & _S_IFMT) == _S_IFDIR};
    return rc;
}
static int with_path(int (*call)(const wchar_t *), const char *path) {
    wchar_t *w = wide(path);
    int rc = w ? call(w) : -1;
    free(w);
    return rc;
}
int uv_unlink(const char *path) { return with_path(_wunlink, path); }
int uv_mkdir(const char *path, int mode) { return (void)mode, with_path(_wmkdir, path); }
int uv_rmdir(const char *path) { return with_path(_wrmdir, path); }
int uv_private_dir(const char *path) { return (void)path, 0; }
int uv_private_file(int fd) { return (void)fd, 0; }
char *uv_last_slash(const char *path) {
    char *a = strrchr(path, '/'), *b = strrchr(path, '\\');
    return a > b ? a : b;
}
void uv_temp_dir(char *out, size_t size) {
    wchar_t w[MAX_PATH + 2];
    DWORD n = GetTempPathW(MAX_PATH + 2, w);
    if (!n || n > MAX_PATH + 1 || !narrow(w, out, size)) strlcpy(out, ".", size);
}
bool uv_program_dir(char out[UV_PATH]) {
    wchar_t *w = uv_alloc(UV_PATH * sizeof *w);
    DWORD n = GetModuleFileNameW(NULL, w, UV_PATH);
    bool ok = n && n < UV_PATH && narrow(w, out, UV_PATH);
    free(w);
    char *slash = ok ? uv_last_slash(out) : NULL;
    if (slash) *slash = 0;
    return slash != NULL;
}
bool uv_random(void *out, size_t n) {
    for (uint8_t *p = out; n; n--) {
        unsigned v;
        if (rand_s(&v)) return false;       /* from the system's generator */
        *p++ = (uint8_t)v;
    }
    return true;
}

void uv_system_text(uint32_t code, char *out, size_t size) {
    wchar_t w[400] = L"";
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), w, 400, NULL);
    if (!n) n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, w, 400, NULL);
    while (n && (w[n - 1] == '\n' || w[n - 1] == '\r' || w[n - 1] == ' ' || w[n - 1] == '.')) w[--n] = 0;
    if (!n || !narrow(w, out, size)) snprintf(out, size, "system error 0x%08x", (unsigned)code);
}
void *uv_library(const char *path, char *why, size_t size) {
    wchar_t *w = wide(path), *full = NULL;
    /* This flag needs a full path. What the library itself loads comes from its folder or the system's, never from the current one. */
    DWORD n = w ? GetFullPathNameW(w, 0, NULL, NULL) : 0;
    if (n) full = uv_alloc((n + 1) * sizeof *full), GetFullPathNameW(w, n + 1, full, NULL);
    HMODULE lib = full ? LoadLibraryExW(full, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32) : NULL;
    if (!lib) {
        char text[512];
        uv_system_text(GetLastError(), text, sizeof text);
        snprintf(why, size, "%s: %s", path, text);
    }
    free(w), free(full);
    return (void *)lib;
}
void *uv_symbol(void *library, const char *name) { return (void *)(uintptr_t)GetProcAddress((HMODULE)library, name); }

uv_sem *uv_sem_new(void) {
    HANDLE s = CreateSemaphoreW(NULL, 0, LONG_MAX, NULL);
    if (!s) abort();
    return (uv_sem *)s;
}
void uv_sem_free(uv_sem *s) { CloseHandle((HANDLE)s); }
void uv_sem_signal(uv_sem *s) { ReleaseSemaphore((HANDLE)s, 1, NULL); }
bool uv_sem_wait(uv_sem *s, uint32_t ms) { return WaitForSingleObject((HANDLE)s, ms) == WAIT_OBJECT_0; }
uint64_t uv_now_ns(void) {
    LARGE_INTEGER rate, now;
    QueryPerformanceFrequency(&rate), QueryPerformanceCounter(&now);
    uint64_t t = (uint64_t)now.QuadPart, f = (uint64_t)rate.QuadPart;
    return t / f * 1000000000 + t % f * 1000000000 / f;
}
void uv_cond_wait(pthread_cond_t *c, pthread_mutex_t *m, uint64_t ns) {
    struct timespec wait = {.tv_sec = (time_t)(ns / 1000000000), .tv_nsec = (long)(ns % 1000000000)};
    pthread_cond_timedwait_relative_np(c, m, &wait);
}
void uv_name_thread(const char *name) { pthread_setname_np(pthread_self(), name); }
int uv_thread(void *(*run)(void *), void *ctx) {
    pthread_t thread;
    int rc = pthread_create(&thread, NULL, run, ctx);
    return rc ? rc : pthread_detach(thread);
}
int32_t uv_cores(bool *fast) {
    DWORD_PTR own, all;
    *fast = false;
    if (GetProcessAffinityMask(GetCurrentProcess(), &own, &all) && own) return __builtin_popcountll(own);
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return (int32_t)info.dwNumberOfProcessors;
}
