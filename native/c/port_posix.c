/* port.h on macOS and Linux. */
#include "port.h"
#include "uv_internal.h"
#include <dlfcn.h>
#include <sys/stat.h>
#include <time.h>
#ifdef __APPLE__
#include <dispatch/dispatch.h>
#include <mach-o/dyld.h>
#include <sys/random.h>
#include <sys/sysctl.h>
#else
#include <sched.h>
#include <semaphore.h>
#include <sys/random.h>
#endif

int uv_open(const char *path, int flags, int mode) { return open(path, flags, mode); }
ssize_t uv_pread(int fd, void *to, size_t n, int64_t at) { return pread(fd, to, n, at); }
ssize_t uv_pwrite(int fd, const void *from, size_t n, int64_t at) { return pwrite(fd, from, n, at); }
static int told(int rc, const struct stat *s, uv_stat *st) {
    if (!rc) *st = (uv_stat){s->st_size, S_ISREG(s->st_mode), S_ISDIR(s->st_mode), S_ISLNK(s->st_mode)};
    return rc;
}
int uv_stat_path(const char *path, bool follow, uv_stat *st) {
    struct stat s;
    return told(follow ? stat(path, &s) : lstat(path, &s), &s, st);
}
int uv_stat_fd(int fd, uv_stat *st) {
    struct stat s;
    return told(fstat(fd, &s), &s, st);
}
int uv_unlink(const char *path) { return unlink(path); }
int uv_mkdir(const char *path, int mode) { return mkdir(path, (mode_t)mode); }
int uv_rmdir(const char *path) { return rmdir(path); }
int uv_private_dir(const char *path) {
    struct stat s;
    return !stat(path, &s) && (s.st_mode & 0777) == 0700 ? 0 : chmod(path, 0700);
}
int uv_private_file(int fd) { return fchmod(fd, 0600); }
char *uv_last_slash(const char *path) { return strrchr(path, '/'); }

void uv_temp_dir(char *out, size_t size) {
    const char *tmp = getenv("TMPDIR");
    size_t n = 0;
#ifdef __APPLE__
    n = confstr(_CS_DARWIN_USER_TEMP_DIR, out, size);
#endif
    if (tmp && *tmp) strlcpy(out, tmp, size);
    else if (!n || n > size) strlcpy(out, "/tmp", size);
}

bool uv_program_dir(char out[UV_PATH]) {
#ifdef __APPLE__
    char exe[UV_PATH];
    uint32_t size = sizeof exe;
    if (_NSGetExecutablePath(exe, &size) || !realpath(exe, out)) return false;
#else
    if (!realpath("/proc/self/exe", out)) return false;
#endif
    char *slash = strrchr(out, '/');
    if (slash) *slash = 0;
    return slash != NULL;
}
bool uv_random(void *out, size_t n) { return !getentropy(out, n); }

void *uv_library(const char *path, char *why, size_t size) {
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) strlcpy(why, dlerror(), size);
    return lib;
}
void *uv_symbol(void *library, const char *name) { return dlsym(library, name); }

uint64_t uv_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
}

#ifdef __APPLE__
uv_sem *uv_sem_new(void) { return (uv_sem *)dispatch_semaphore_create(0); }
void uv_sem_free(uv_sem *s) { dispatch_release((dispatch_semaphore_t)s); }
void uv_sem_signal(uv_sem *s) { dispatch_semaphore_signal((dispatch_semaphore_t)s); }
bool uv_sem_wait(uv_sem *s, uint32_t ms) { return !dispatch_semaphore_wait((dispatch_semaphore_t)s, ms ? dispatch_time(DISPATCH_TIME_NOW, (int64_t)ms * 1000000) : DISPATCH_TIME_NOW); }
void uv_cond_wait(pthread_cond_t *c, pthread_mutex_t *m, uint64_t ns) {
    struct timespec wait = {.tv_sec = (time_t)(ns / 1000000000), .tv_nsec = (long)(ns % 1000000000)};
    pthread_cond_timedwait_relative_np(c, m, &wait);
}
void uv_apply(size_t count, void *ctx, void (*run)(void *, size_t)) { dispatch_apply_f(count, DISPATCH_APPLY_AUTO, ctx, run); }
int32_t uv_cores(bool *fast) {
    int32_t n = 0;
    size_t size = sizeof n;
    *fast = !sysctlbyname("hw.perflevel0.logicalcpu", &n, &size, NULL, 0) && n > 0;
    return *fast ? n : (int32_t)sysconf(_SC_NPROCESSORS_ONLN);
}
#else
static struct timespec in(uint64_t ns) {
    uint64_t end = uv_now_ns() + ns;
    return (struct timespec){.tv_sec = (time_t)(end / 1000000000), .tv_nsec = (long)(end % 1000000000)};
}
struct uv_sem { sem_t sem; };
uv_sem *uv_sem_new(void) {
    uv_sem *s = uv_alloc(sizeof *s);
    sem_init(&s->sem, 0, 0);
    return s;
}
void uv_sem_free(uv_sem *s) { sem_destroy(&s->sem), free(s); }
void uv_sem_signal(uv_sem *s) { sem_post(&s->sem); }
bool uv_sem_wait(uv_sem *s, uint32_t ms) {
    struct timespec end = in(ms * 1000000ull);
    int rc;
    while ((rc = ms ? sem_clockwait(&s->sem, CLOCK_MONOTONIC, &end) : sem_trywait(&s->sem)) && errno == EINTR) {}
    return !rc;
}
void uv_cond_wait(pthread_cond_t *c, pthread_mutex_t *m, uint64_t ns) {
    struct timespec end = in(ns);
    pthread_cond_clockwait(c, m, CLOCK_MONOTONIC, &end);
}
/* The cores this process may use: a container or taskset can allow fewer than there are. */
int32_t uv_cores(bool *fast) {
    cpu_set_t set;
    *fast = false;
    return sched_getaffinity(0, sizeof set, &set) ? (int32_t)sysconf(_SC_NPROCESSORS_ONLN) : CPU_COUNT(&set);
}
#endif

void uv_name_thread(const char *name) {
#ifdef __APPLE__
    pthread_setname_np(name);
#else
    char cut[16];                           /* all that Linux takes */
    strlcpy(cut, name, sizeof cut);
    pthread_setname_np(pthread_self(), cut);
#endif
}
int uv_thread(void *(*run)(void *), void *ctx) {
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
#ifdef __APPLE__
    pthread_attr_set_qos_class_np(&attr, QOS_CLASS_USER_INITIATED, 0);
#endif
    int rc = pthread_create(&thread, &attr, run, ctx);
    pthread_attr_destroy(&attr);
    return rc;
}
