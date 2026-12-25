// What src/lib.clack calls. Each function passes its arguments on; C converts them, with the types of the system's headers.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#include <sys/mount.h>
#include <sys/sysctl.h>
#else
#include <sys/vfs.h>
#endif

// A text of Clack, and the two structs of src/lib.clack that are copied, not passed through.
struct text { const char *data; size_t len, cap; };
struct fs_info { 
#ifdef __APPLE__
    uint32_t f_bsize;
#else
    int64_t f_bsize;
#endif
    uint64_t f_blocks, f_bfree, f_bavail, f_files, f_ffree;
};
struct unix_address {
    uint8_t sun_len;
#ifdef __APPLE__
    uint8_t sun_family;
#else
    uint16_t sun_family;
#endif
    struct text sun_path;
};
uid_t clackc_geteuid(void) { return geteuid(); }
uid_t clackc_getuid(void) { return getuid(); }
pid_t clackc_getppid(void) { return getppid(); }
pid_t clackc_getpgid(pid_t pid) { return getpgid(pid); }
pid_t clackc_setsid(void) { return setsid(); }
pid_t clackc_fork(void) { return fork(); }
pid_t clackc_waitpid(pid_t pid, int *status, int options) { return waitpid(pid, status, options); }
int clackc_kill(pid_t pid, int sig) { return kill(pid, sig); }
void clackc__exit(int status) { _exit(status); }
mode_t clackc_umask(mode_t mask) { return umask(mask); }
size_t clackc_signal(int sig, void (*handler)(int32_t)) { return (size_t)signal(sig, handler); }
size_t clackc_pthread_self(void) { return (size_t)pthread_self(); }
int clackc_open(const char *path, int flags, unsigned mode) { return open(path, flags, mode); }
int clackc_openat(int fd, const char *path, int flags, unsigned mode) { return openat(fd, path, flags, mode); }
int clackc_close(int fd) { return close(fd); }
ssize_t clackc_read(int fd, void *buffer, size_t count) { return read(fd, buffer, count); }
ssize_t clackc_write(int fd, const void *buffer, size_t count) { return write(fd, buffer, count); }
int clackc_pipe(int *fds) { return pipe(fds); }
int clackc_fsync(int fd) { return fsync(fd); }
int clackc_flock(int fd, int operation) { return flock(fd, operation); }
int clackc_fcntl(int fd, int command, int argument) { return fcntl(fd, command, argument); }
int clackc_fchmod(int fd, mode_t mode) { return fchmod(fd, mode); }
int clackc_access(const char *path, int mode) { return access(path, mode); }
int clackc_mkfifo(const char *path, mode_t mode) { return mkfifo(path, mode); }
int clackc_mkdirat(int fd, const char *path, mode_t mode) { return mkdirat(fd, path, mode); }
size_t clackc_mkdtemp(char *template_) { return (size_t)mkdtemp(template_); }
int clackc_unlinkat(int fd, const char *path, int flags) { return unlinkat(fd, path, flags); }
int clackc_renameat(int from_fd, const char *from, int to_fd, const char *to) { return renameat(from_fd, from, to_fd, to); }
int clackc_linkat(int from_fd, const char *from, int to_fd, const char *to, int flags) { return linkat(from_fd, from, to_fd, to, flags); }
int clackc_symlinkat(const char *target, int fd, const char *path) { return symlinkat(target, fd, path); }
int clackc_stat(const char *path, void *out) { return stat(path, out); }
int clackc_fstatat(int fd, const char *path, void *out, int flags) { return fstatat(fd, path, out, flags); }
int clackc_statfs(const char *path, struct fs_info *out) {
    struct statfs s;
    int r = statfs(path, &s);
    if (r == 0) *out = (struct fs_info){ .f_bsize = s.f_bsize, .f_blocks = s.f_blocks, .f_bfree = s.f_bfree, .f_bavail = s.f_bavail, .f_files = s.f_files, .f_ffree = s.f_ffree };
    return r;
}
size_t clackc_fdopendir(int fd) { return (size_t)fdopendir(fd); }
size_t clackc_readdir(size_t dir) { return (size_t)readdir((DIR *)dir); }
size_t clackc_d_name(size_t entry) { return (size_t)((struct dirent *)entry)->d_name; }
int clackc_closedir(size_t dir) { return closedir((DIR *)dir); }
int clackc_getpwuid_r(uid_t uid, struct passwd *entry, char *buffer, size_t length, struct passwd **result) { return getpwuid_r(uid, entry, buffer, length, result); }
size_t clackc_confstr(int name, char *buffer, size_t length) { return confstr(name, buffer, length); }
int clackc_socket(int domain, int kind, int protocol) { return socket(domain, kind, protocol); }
int clackc_connect(int fd, const struct unix_address *from, socklen_t length) {
    struct sockaddr_un to = { .sun_family = AF_UNIX };
    (void)length;  // that of the C struct is used
    if (from->sun_path.len >= sizeof(to.sun_path) || memchr(from->sun_path.data, 0, from->sun_path.len)) { errno = ENAMETOOLONG; return -1; }
    memcpy(to.sun_path, from->sun_path.data, from->sun_path.len);
#ifdef __APPLE__
    to.sun_len = sizeof(to);
#endif
    return connect(fd, (const struct sockaddr *)&to, sizeof(to));
}
int clackc_getsockopt(int fd, int level, int name, void *value, socklen_t *length) { return getsockopt(fd, level, name, value, length); }
int clackc_poll(struct pollfd *fds, nfds_t count, int timeout) { return poll(fds, count, timeout); }
int clackc_clock_gettime(clockid_t clock_, struct timespec *out) { return clock_gettime(clock_, out); }
int clackc_errno(void) { return errno; }
void clackc_set_errno(int value) { errno = value; }
size_t clackc_strlen(size_t address) { return strlen((const char *)address); }
void clackc_memcpy(uint8_t *to, size_t from, size_t count) { memcpy(to, (const void *)from, count); }
#ifdef __APPLE__
size_t clackc___error(void) { return (size_t)__error(); }
int clackc_getpeereid(int fd, uid_t *uid, gid_t *gid) { return getpeereid(fd, uid, gid); }
int clackc_renameatx_np(int from_fd, const char *from, int to_fd, const char *to, unsigned flags) { return renameatx_np(from_fd, from, to_fd, to, flags); }
int clackc_sysctl(int *name, unsigned name_length, void *old, size_t *old_length, void *new_, size_t new_length) { return sysctl(name, name_length, old, old_length, new_, new_length); }
int clackc_proc_pidinfo(int pid, int flavor, uint64_t argument, void *buffer, int size) { return proc_pidinfo(pid, flavor, argument, buffer, size); }
int clackc_proc_name(int pid, void *buffer, uint32_t size) { return proc_name(pid, buffer, size); }
int clackc_proc_pid_rusage(int pid, int flavor, void *out) { return proc_pid_rusage(pid, flavor, (rusage_info_t *)out); }
#else
size_t clackc___errno_location(void) { return (size_t)__errno_location(); }
#endif
