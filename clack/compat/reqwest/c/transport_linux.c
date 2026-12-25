/* Linux HTTP/HTTPS transport over POSIX sockets + OpenSSL 3.5 LTS (static).
 * Waits on sockets through Clack's clack_wait_fd / poll so task::timeout and abort() work. */
#define _POSIX_C_SOURCE 200809L
#include "tls_openssl.h"
#include "clack_rt.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

typedef struct Conn {
    int fd;
    SSL_CTX *ctx;
    SSL *ssl;
    uint8_t *out;
    size_t out_len, out_pos, out_cap;
    bool failed;
    int64_t domain, code;
    char why[512];
} Conn;

static pthread_once_t sigpipe_once = PTHREAD_ONCE_INIT;
static void ignore_sigpipe(void) { signal(SIGPIPE, SIG_IGN); }

int64_t clk_rq_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

bool clk_rq_is_certificate(Vec *der) { return rq_is_cert_der(der); }

bool clk_rq_address(Str text, Vec *out) {
    uint8_t bytes[16];
    char s[64];
    if (!text.len || text.len >= sizeof s || memchr(text.data, 0, text.len)) return false;
    memcpy(s, text.data, text.len);
    s[text.len] = 0;
    size_t n = inet_pton(AF_INET, s, bytes) == 1 ? 4 : inet_pton(AF_INET6, s, bytes) == 1 ? 16 : 0;
    if (!n) return false;
    if (out->cap) clack_free(out->data);
    uint8_t *buf = rq_need(clack_alloc(n));
    memcpy(buf, bytes, n);
    *out = (Vec){buf, n, n, 1};
    return true;
}

/* Wait for fd readiness (want_read / want_write) respecting deadline `end` and Clack task cancellation. */
static int64_t wait_fd_rw(int fd, bool want_read, bool want_write, int64_t end) {
    bool stoppable = clack_stoppable();
    for (;;) {
        if (stoppable && clack_stopped()) return RQ_STOPPED;
        int64_t now = clk_rq_now();
        int64_t left = end < 0 ? 3600000 : end - now;
        if (left <= 0) return RQ_TIMEOUT;
        if (stoppable) {
            if (clack_stop_ops->giving_up()) return RQ_STOPPED;
            int64_t d = clack_stop_ops->left_ms();
            if (d >= 0 && d < left) left = d;
            if (left <= 0) return RQ_STOPPED;
        }
        struct pollfd p[2];
        p[0].fd = fd;
        p[0].events = (short)((want_read ? POLLIN : 0) | (want_write ? POLLOUT : 0));
        p[0].revents = 0;
        p[1].fd = stoppable ? clack_stop_ops->wake_fd() : -1;
        p[1].events = POLLIN;
        p[1].revents = 0;
        int timeout_ms = left > 3600000 ? 3600000 : (int)left;
        int n = poll(p, stoppable ? 2 : 1, timeout_ms);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 1;
        }
        if (n > 0 && p[0].revents) return 1;
        if (stoppable && (clack_stopped() || clack_stop_ops->giving_up())) return RQ_STOPPED;
        if (end >= 0 && clk_rq_now() >= end) return RQ_TIMEOUT;
    }
}

static bool load_linux_system_certs(SSL_CTX *ctx) {
    bool ok = SSL_CTX_set_default_verify_paths(ctx) == 1;
    static const char *const bundles[] = {
        "/etc/ssl/certs/ca-certificates.crt",
        "/etc/pki/tls/certs/ca-bundle.crt",
        "/etc/ssl/ca-bundle.pem",
        "/etc/ssl/cert.pem",
        NULL
    };
    if (!getenv("SSL_CERT_FILE")) {
        for (int i = 0; bundles[i]; ++i) {
            if (access(bundles[i], R_OK) == 0) {
                SSL_CTX_load_verify_locations(ctx, bundles[i], NULL);
                ok = true;
                break;
            }
        }
    }
    ERR_clear_error();
    return ok;
}

static int64_t connect_tcp(const char *host, int port, int64_t end, int *out_fd, int64_t *domain, int64_t *code, char *why, size_t room) {
    char port_s[16];
    snprintf(port_s, sizeof port_s, "%d", port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    int gai = getaddrinfo(host, port_s, &hints, &res);
    if (gai != 0 || !res) {
        *domain = RQ_BY_DNS;
        *code = gai;
        snprintf(why, room, "%s", gai_strerror(gai));
        return RQ_FAILED;
    }

    int last_err = ECONNREFUSED;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) { last_err = errno; continue; }
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) {
            freeaddrinfo(res);
            *out_fd = fd;
            return 1;
        }
        if (errno != EINPROGRESS) {
            last_err = errno;
            close(fd);
            continue;
        }
        int64_t w = wait_fd_rw(fd, false, true, end);
        if (w < 0) {
            close(fd);
            freeaddrinfo(res);
            return w;
        }
        int so_err = 0;
        socklen_t slen = sizeof so_err;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
            freeaddrinfo(res);
            *out_fd = fd;
            return 1;
        }
        last_err = so_err ? so_err : ECONNREFUSED;
        close(fd);
    }
    freeaddrinfo(res);
    *domain = RQ_BY_SYSTEM;
    *code = last_err;
    strerror_r(last_err, why, room);
    return RQ_FAILED;
}

static int64_t proxy_connect(int fd, const char *to, int port, const char *user, const char *password,
                             int64_t end, int64_t *domain, int64_t *code, char *why, size_t room) {
    size_t req_len = 0;
    char *req = rq_build_connect(to, port, user, password, &req_len);
    size_t sent = 0;
    while (sent < req_len) {
        ssize_t n = send(fd, req + sent, req_len - sent, MSG_NOSIGNAL);
        if (n > 0) { sent += (size_t)n; continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            int64_t w = wait_fd_rw(fd, false, true, end);
            if (w < 0) { OPENSSL_cleanse(req, req_len); free(req); return w; }
            continue;
        }
        int e = errno;
        OPENSSL_cleanse(req, req_len);
        free(req);
        *domain = RQ_BY_SYSTEM;
        *code = e;
        strerror_r(e, why, room);
        return RQ_FAILED;
    }
    OPENSSL_cleanse(req, req_len);
    free(req);

    /* Read proxy response headers byte-by-byte up to \r\n\r\n so zero TLS bytes are consumed. */
    char resp[8192];
    size_t rlen = 0;
    while (rlen + 1 < sizeof resp) {
        ssize_t n = recv(fd, resp + rlen, 1, 0);
        if (n == 1) {
            ++rlen;
            resp[rlen] = 0;
            if (rlen >= 4 && memcmp(resp + rlen - 4, "\r\n\r\n", 4) == 0) break;
            continue;
        }
        if (n == 0) {
            *domain = RQ_BY_SYSTEM;
            *code = ECONNRESET;
            snprintf(why, room, "proxy closed connection during CONNECT");
            return RQ_FAILED;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            int64_t w = wait_fd_rw(fd, true, false, end);
            if (w < 0) return w;
            continue;
        }
        int e = errno;
        *domain = RQ_BY_SYSTEM;
        *code = e;
        strerror_r(e, why, room);
        return RQ_FAILED;
    }
    int status = 0;
    if (sscanf(resp, "HTTP/%*d.%*d %d", &status) != 1 || status < 200 || status >= 300) {
        *domain = RQ_BY_SYSTEM;
        *code = ECONNREFUSED;
        snprintf(why, room, "proxy CONNECT failed with status %d", status);
        return RQ_FAILED;
    }
    return 1;
}

static void record_sys_fail(Conn *c, int err) {
    if (c->failed) return;
    c->failed = true;
    c->domain = RQ_BY_SYSTEM;
    c->code = err;
    strerror_r(err, c->why, sizeof c->why);
}

static void record_ssl_fail(Conn *c) {
    if (c->failed) return;
    c->failed = true;
    rq_explain_ssl(c->ssl, &c->domain, &c->code, c->why, sizeof c->why);
}

/* Flush queued outgoing bytes non-blockingly. Returns 1 if drained, 0 if would block, -1 on error. */
static int flush_out(Conn *c, bool *want_read, bool *want_write) {
    *want_read = false;
    *want_write = false;
    while (c->out_pos < c->out_len) {
        size_t rem = c->out_len - c->out_pos;
        if (c->ssl) {
            int chunk = rem > 65536 ? 65536 : (int)rem;
            ERR_clear_error();
            int n = SSL_write(c->ssl, c->out + c->out_pos, chunk);
            if (n > 0) { c->out_pos += (size_t)n; continue; }
            int se = SSL_get_error(c->ssl, n);
            if (se == SSL_ERROR_WANT_WRITE) { *want_write = true; return 0; }
            if (se == SSL_ERROR_WANT_READ)  { *want_read = true; return 0; }
            if (se == SSL_ERROR_SYSCALL && errno) record_sys_fail(c, errno);
            else record_ssl_fail(c);
            return -1;
        } else {
            ssize_t n = send(c->fd, c->out + c->out_pos, rem, MSG_NOSIGNAL);
            if (n > 0) { c->out_pos += (size_t)n; continue; }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                *want_write = true;
                return 0;
            }
            record_sys_fail(c, n < 0 ? errno : EPIPE);
            return -1;
        }
    }
    c->out_pos = c->out_len = 0;
    return 1;
}

int64_t clk_rq_open(Str to, int64_t port, bool tls, Str host, Vec *roots, Str proxy, int64_t proxy_port,
                    Str proxy_user, Str proxy_password, int64_t end, int64_t *domain, int64_t *code, Str *why) {
    pthread_once(&sigpipe_once, ignore_sigpipe);
    *domain = RQ_BY_SYSTEM;
    *code = EINVAL;
    if (!to.len || !rq_valid_str(to) || !rq_valid_str(host) || !rq_valid_str(proxy) ||
        !rq_valid_str(proxy_user) || !rq_valid_str(proxy_password)) return RQ_FAILED;

    char *to_s = rq_dup_str(to);
    char *host_s = rq_dup_str(host);
    char *proxy_s = rq_dup_str(proxy);
    char *user_s = rq_dup_str(proxy_user);
    char *pass_s = rq_dup_str(proxy_password);
    char err_why[512] = {0};

    int fd = -1;
    int64_t rc = connect_tcp(proxy.len ? proxy_s : to_s, (int)(proxy.len ? proxy_port : port), end, &fd, domain, code, err_why, sizeof err_why);
    if (rc > 0 && proxy.len) {
        rc = proxy_connect(fd, to_s, (int)port, user_s, pass_s, end, domain, code, err_why, sizeof err_why);
    }
    OPENSSL_cleanse(pass_s, strlen(pass_s));
    free(pass_s);
    free(user_s);
    free(proxy_s);
    free(to_s);

    if (rc <= 0) {
        if (fd >= 0) close(fd);
        free(host_s);
        if (rc == RQ_FAILED) rq_set_text(why, err_why);
        return rc;
    }

    Conn *c = rq_need(calloc(1, sizeof *c));
    c->fd = fd;

    if (tls) {
        c->ctx = rq_make_ssl_ctx(roots, load_linux_system_certs);
        if (!c->ctx) {
            free(host_s); close(c->fd); free(c);
            *domain = RQ_BY_TLS; *code = 1; rq_set_text(why, "SSL_CTX_new failed");
            return RQ_FAILED;
        }
        c->ssl = SSL_new(c->ctx);
        if (!c->ssl) {
            free(host_s); SSL_CTX_free(c->ctx); close(c->fd); free(c);
            *domain = RQ_BY_TLS; *code = 1; rq_set_text(why, "SSL_new failed");
            return RQ_FAILED;
        }
        uint8_t ip_bytes[16];
        size_t ip_len = inet_pton(AF_INET, host_s, ip_bytes) == 1 ? 4 :
                        inet_pton(AF_INET6, host_s, ip_bytes) == 1 ? 16 : 0;
        if (!rq_configure_ssl_host(c->ssl, host_s, ip_bytes, ip_len) || SSL_set_fd(c->ssl, c->fd) != 1) {
            free(host_s); SSL_free(c->ssl); SSL_CTX_free(c->ctx); close(c->fd); free(c);
            *domain = RQ_BY_TLS; *code = 1; rq_set_text(why, "TLS host configuration failed");
            return RQ_FAILED;
        }
        for (;;) {
            ERR_clear_error();
            int r = SSL_connect(c->ssl);
            if (r == 1) break;
            int se = SSL_get_error(c->ssl, r);
            if (se == SSL_ERROR_WANT_READ || se == SSL_ERROR_WANT_WRITE) {
                int64_t w = wait_fd_rw(c->fd, se == SSL_ERROR_WANT_READ, se == SSL_ERROR_WANT_WRITE, end);
                if (w < 0) {
                    free(host_s); SSL_free(c->ssl); SSL_CTX_free(c->ctx); close(c->fd); free(c);
                    return w;
                }
                continue;
            }
            if (se == SSL_ERROR_SYSCALL && errno && SSL_get_verify_result(c->ssl) == X509_V_OK) {
                *domain = RQ_BY_SYSTEM;
                *code = errno;
                strerror_r(errno, err_why, sizeof err_why);
            } else {
                rq_explain_ssl(c->ssl, domain, code, err_why, sizeof err_why);
            }
            free(host_s); SSL_free(c->ssl); SSL_CTX_free(c->ctx); close(c->fd); free(c);
            rq_set_text(why, err_why);
            return RQ_FAILED;
        }
    }
    free(host_s);
    return (int64_t)(intptr_t)c;
}

void clk_rq_send(int64_t handle, Vec *bytes) {
    Conn *c = (Conn *)(intptr_t)handle;
    if (!bytes || !bytes->len || c->failed) return;
    size_t need_cap = c->out_len + bytes->len;
    if (need_cap > c->out_cap) {
        size_t cap = c->out_cap ? c->out_cap * 2 : 4096;
        while (cap < need_cap) cap *= 2;
        c->out = rq_need(realloc(c->out, cap));
        c->out_cap = cap;
    }
    memcpy(c->out + c->out_len, bytes->data, bytes->len);
    c->out_len += bytes->len;
    bool wr = false, ww = false;
    flush_out(c, &wr, &ww);
}

int64_t clk_rq_read(int64_t handle, int64_t most, int64_t end, Vec *out, int64_t *domain, int64_t *code, Str *why) {
    Conn *c = (Conn *)(intptr_t)handle;
    size_t cap_read = most > 0 ? (size_t)most : 65536;
    uint8_t *tmp = rq_need(malloc(cap_read));

    for (;;) {
        bool wr_out = false, ww_out = false;
        if (c->out_pos < c->out_len) {
            if (flush_out(c, &wr_out, &ww_out) < 0) {
                free(tmp);
                *domain = c->domain; *code = c->code; rq_set_text(why, c->why);
                return RQ_FAILED;
            }
        }
        if (c->failed) {
            free(tmp);
            *domain = c->domain; *code = c->code; rq_set_text(why, c->why);
            return RQ_FAILED;
        }
        if (c->ssl) {
            int chunk = cap_read > 65536 ? 65536 : (int)cap_read;
            ERR_clear_error();
            int n = SSL_read(c->ssl, tmp, chunk);
            if (n > 0) {
                size_t want = out->len + (size_t)n;
                if (out->cap < want) {
                    uint8_t *grown = rq_need(clack_alloc(want));
                    if (out->len) memcpy(grown, out->data, out->len);
                    if (out->cap) clack_free(out->data);
                    out->data = grown;
                    out->cap = want;
                }
                if (!out->elem_size) out->elem_size = 1;
                memcpy(out->data + out->len, tmp, (size_t)n);
                out->len += (size_t)n;
                free(tmp);
                return (int64_t)n;
            }
            int se = SSL_get_error(c->ssl, n);
            if (se == SSL_ERROR_ZERO_RETURN) { free(tmp); return 0; }
            if (se == SSL_ERROR_WANT_READ || se == SSL_ERROR_WANT_WRITE) {
                int64_t w = wait_fd_rw(c->fd, (se == SSL_ERROR_WANT_READ) || wr_out, (se == SSL_ERROR_WANT_WRITE) || ww_out, end);
                if (w < 0) { free(tmp); return w; }
                continue;
            }
            if (se == SSL_ERROR_SYSCALL && errno == 0 && n == 0) { free(tmp); return 0; }
            if (se == SSL_ERROR_SYSCALL && errno) record_sys_fail(c, errno);
            else record_ssl_fail(c);
            free(tmp);
            *domain = c->domain; *code = c->code; rq_set_text(why, c->why);
            return RQ_FAILED;
        } else {
            ssize_t n = recv(c->fd, tmp, cap_read, 0);
            if (n > 0) {
                size_t want = out->len + (size_t)n;
                if (out->cap < want) {
                    uint8_t *grown = rq_need(clack_alloc(want));
                    if (out->len) memcpy(grown, out->data, out->len);
                    if (out->cap) clack_free(out->data);
                    out->data = grown;
                    out->cap = want;
                }
                if (!out->elem_size) out->elem_size = 1;
                memcpy(out->data + out->len, tmp, (size_t)n);
                out->len += (size_t)n;
                free(tmp);
                return (int64_t)n;
            }
            if (n == 0) { free(tmp); return 0; }
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                int64_t w = wait_fd_rw(c->fd, true, ww_out, end);
                if (w < 0) { free(tmp); return w; }
                continue;
            }
            record_sys_fail(c, errno);
            free(tmp);
            *domain = c->domain; *code = c->code; rq_set_text(why, c->why);
            return RQ_FAILED;
        }
    }
}

int64_t clk_rq_tls(int64_t handle, bool suite) {
    Conn *c = (Conn *)(intptr_t)handle;
    return rq_tls_info(c->ssl, suite);
}

void clk_rq_close(int64_t handle) {
    Conn *c = (Conn *)(intptr_t)handle;
    if (!c) return;
    if (c->ssl) { SSL_shutdown(c->ssl); SSL_free(c->ssl); }
    if (c->ctx) SSL_CTX_free(c->ctx);
    if (c->fd >= 0) close(c->fd);
    free(c->out);
    free(c);
}
