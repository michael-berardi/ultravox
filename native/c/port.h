/* What the systems do differently, under one name: port_posix.c (macOS and Linux) and port_windows.c. Paths are UTF-8. */
#ifndef UV_PORT_H
#define UV_PORT_H
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef _WIN32
#define UV_HIDDEN
#define UV_PATH 4096
#define O_CLOEXEC O_NOINHERIT
#define O_NOFOLLOW 0x10000000               /* uv_open knows it */
#define O_NONBLOCK 0
#else
#define UV_HIDDEN __attribute__((visibility("hidden")))
#define UV_PATH PATH_MAX
#endif
#ifndef __APPLE__
UV_HIDDEN size_t uv_strlcpy(char *to, const char *from, size_t size);
#undef strlcpy
#define strlcpy uv_strlcpy
#endif

/* Files. As the calls of the same name: -1 and errno. */
typedef struct uv_stat { int64_t size; bool file, dir, link; } uv_stat;
UV_HIDDEN int uv_open(const char *path, int flags, int mode);
UV_HIDDEN ssize_t uv_pread(int fd, void *to, size_t n, int64_t at);
UV_HIDDEN ssize_t uv_pwrite(int fd, const void *from, size_t n, int64_t at);
UV_HIDDEN int uv_stat_path(const char *path, bool follow, uv_stat *st);
UV_HIDDEN int uv_stat_fd(int fd, uv_stat *st);
UV_HIDDEN int uv_unlink(const char *path);
UV_HIDDEN int uv_mkdir(const char *path, int mode);
UV_HIDDEN int uv_rmdir(const char *path);
UV_HIDDEN int uv_private_dir(const char *path);     /* mode 0700; nothing on Windows, where the profile folder decides */
UV_HIDDEN int uv_private_file(int fd);              /* mode 0600, likewise */
UV_HIDDEN char *uv_last_slash(const char *path);    /* or NULL */
UV_HIDDEN void uv_temp_dir(char *out, size_t size);
UV_HIDDEN bool uv_program_dir(char out[UV_PATH]);   /* links resolved */
UV_HIDDEN bool uv_random(void *out, size_t n);

/* Libraries. */
UV_HIDDEN void *uv_library(const char *path, char *why, size_t size);
UV_HIDDEN void *uv_symbol(void *library, const char *name);

/* Threads. */
typedef struct uv_sem uv_sem;
UV_HIDDEN uv_sem *uv_sem_new(void);
UV_HIDDEN void uv_sem_free(uv_sem *s);
UV_HIDDEN void uv_sem_signal(uv_sem *s);
UV_HIDDEN bool uv_sem_wait(uv_sem *s, uint32_t ms);  /* false: nobody signalled */
UV_HIDDEN uint64_t uv_now_ns(void);                  /* only grows */
UV_HIDDEN void uv_cond_wait(pthread_cond_t *c, pthread_mutex_t *m, uint64_t ns);
UV_HIDDEN int uv_thread(void *(*run)(void *), void *ctx);    /* detached, for work the user waits for; 0 or an errno */
UV_HIDDEN void uv_name_thread(const char *name);
UV_HIDDEN void uv_apply(size_t count, void *ctx, void (*run)(void *ctx, size_t i));  /* side by side */
UV_HIDDEN int32_t uv_cores(bool *fast);              /* *fast: these are only the fast ones */
#endif
