/* Windows HTTP/HTTPS transport over Winsock2 + OpenSSL 3.5 LTS (static); Windows decides whom to trust. */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>

#include "tls_openssl.h"
#include "clack_rt.h"

typedef struct Conn {
    SOCKET sock;
    SSL_CTX *ctx;
    SSL *ssl;
    uint8_t *out;
    size_t out_len, out_pos, out_cap;
    bool failed;
    int64_t domain, code;
    char why[512];
} Conn;

static INIT_ONCE wsa_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK init_wsa_cb(PINIT_ONCE o, PVOID p, PVOID *ctx) {
    (void)o; (void)p; (void)ctx;
    WSADATA d;
    WSAStartup(MAKEWORD(2, 2), &d);
    return TRUE;
}
static void ensure_wsa(void) { InitOnceExecuteOnce(&wsa_once, init_wsa_cb, NULL, NULL); }

int64_t clk_rq_now(void) { return (int64_t)GetTickCount64(); }

bool clk_rq_is_certificate(Vec *der) { return rq_is_cert_der(der); }

bool clk_rq_address(Str text, Vec *out) {
    ensure_wsa();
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

static void format_wsa_err(int err, char *buf, size_t room) {
    WCHAR wbuf[256];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, (DWORD)err, 0, wbuf, (DWORD)(sizeof wbuf / sizeof *wbuf), NULL);
    if (n > 0) {
        while (n > 0 && (wbuf[n - 1] == L'\r' || wbuf[n - 1] == L'\n')) wbuf[--n] = 0;
        int m = WideCharToMultiByte(CP_UTF8, 0, wbuf, (int)n, buf, (int)room - 1, NULL, NULL);
        if (m > 0) { buf[m] = 0; return; }
    }
    snprintf(buf, room, "Winsock error %d", err);
}

/* Wait on a non-blocking SOCKET with select(), checking deadline `end` and Clack task cancellation. */
static int64_t wait_sock_rw(SOCKET s, bool want_read, bool want_write, bool check_except, int64_t end) {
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
        int64_t slice = (stoppable && left > 20) ? 20 : (left > 5000 ? 5000 : left);
        fd_set rfds, wfds, efds;
        FD_ZERO(&rfds); FD_ZERO(&wfds); FD_ZERO(&efds);
        if (want_read) FD_SET(s, &rfds);
        if (want_write) FD_SET(s, &wfds);
        if (check_except) FD_SET(s, &efds);
        struct timeval tv;
        tv.tv_sec = (long)(slice / 1000);
        tv.tv_usec = (long)((slice % 1000) * 1000);
        int n = select(0, want_read ? &rfds : NULL, want_write ? &wfds : NULL, check_except ? &efds : NULL, &tv);
        if (n != 0) return 1;
        if (stoppable && (clack_stopped() || clack_stop_ops->giving_up())) return RQ_STOPPED;
        if (end >= 0 && clk_rq_now() >= end) return RQ_TIMEOUT;
    }
}

/* ---- whom to trust: Windows itself says ----
 * Its store of roots is not the list of those it trusts: Windows fetches a root when a chain first needs it. A new
 * computer has a few of its own, and only a chain that Windows builds brings the others. */
static bool is_who_we_asked(X509_STORE_CTX *of, X509 *leaf) {
    X509_VERIFY_PARAM *asked = X509_STORE_CTX_get0_param(of);
    const char *host = asked ? X509_VERIFY_PARAM_get0_host(asked, 0) : NULL;
    if (host) return X509_check_host(leaf, host, 0, X509_VERIFY_PARAM_get_hostflags(asked), NULL) == 1;
    char *ip = asked ? X509_VERIFY_PARAM_get1_ip_asc(asked) : NULL;
    bool ok = ip && X509_check_ip_asc(leaf, ip, 0) == 1;
    OPENSSL_free(ip);
    return ok;
}

static PCCERT_CONTEXT add_to_store(HCERTSTORE store, X509 *x) {
    unsigned char *der = NULL;
    int n = i2d_X509(x, &der);
    PCCERT_CONTEXT made = NULL;
    if (n > 0 && !CertAddEncodedCertificateToStore(store, X509_ASN_ENCODING, der, (DWORD)n, CERT_STORE_ADD_ALWAYS, &made)) made = NULL;
    OPENSSL_free(der);
    return made;
}

/* What Windows says of the chain: ERROR_SUCCESS, or its error. */
static DWORD windows_verdict(X509_STORE_CTX *of, X509 *leaf) {
    DWORD verdict = (DWORD)CERT_E_CHAINING;
    HCERTSTORE sent = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, NULL);
    if (!sent) return verdict;
    PCCERT_CONTEXT first = add_to_store(sent, leaf);
    STACK_OF(X509) *others = X509_STORE_CTX_get0_untrusted(of);
    for (int i = 0; i < sk_X509_num(others); ++i) {
        PCCERT_CONTEXT one = add_to_store(sent, sk_X509_value(others, i));
        if (one) CertFreeCertificateContext(one);
    }
    LPSTR server = (LPSTR)szOID_PKIX_KP_SERVER_AUTH;
    CERT_CHAIN_PARA want = {0};
    want.cbSize = sizeof want;
    want.RequestedUsage.dwType = USAGE_MATCH_TYPE_OR;
    want.RequestedUsage.Usage.cUsageIdentifier = 1;
    want.RequestedUsage.Usage.rgpszUsageIdentifier = &server;
    PCCERT_CHAIN_CONTEXT chain = NULL;
    /* A certificate known here to be revoked is refused. Nothing is asked over the network for it. */
    if (first && CertGetCertificateChain(NULL, first, NULL, sent, &want,
                                         CERT_CHAIN_REVOCATION_CHECK_END_CERT | CERT_CHAIN_REVOCATION_CHECK_CACHE_ONLY, NULL, &chain)) {
        SSL_EXTRA_CERT_CHAIN_POLICY_PARA tls = {0};  /* no name: is_who_we_asked has compared it */
        tls.cbSize = sizeof tls;
        tls.dwAuthType = AUTHTYPE_SERVER;
        CERT_CHAIN_POLICY_PARA policy = {0};
        policy.cbSize = sizeof policy;
        policy.dwFlags = CERT_CHAIN_POLICY_IGNORE_ALL_REV_UNKNOWN_FLAGS;
        policy.pvExtraPolicyPara = &tls;
        CERT_CHAIN_POLICY_STATUS said = {0};
        said.cbSize = sizeof said;
        if (CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &said)) verdict = said.dwError;
        CertFreeCertificateChain(chain);
    }
    if (first) CertFreeCertificateContext(first);
    CertCloseStore(sent, 0);
    return verdict;
}

/* In place of OpenSSL's own check. `own_roots`: the program has given roots beside the system's; OpenSSL knows those alone. */
static int verify_chain(X509_STORE_CTX *of, void *own_roots) {
    X509 *leaf = X509_STORE_CTX_get0_cert(of);
    int why = X509_V_ERR_CERT_REJECTED;
    if (leaf && !is_who_we_asked(of, leaf)) why = X509_V_ERR_HOSTNAME_MISMATCH;
    else if (leaf) switch (windows_verdict(of, leaf)) {
    case ERROR_SUCCESS:
        X509_STORE_CTX_set_error(of, X509_V_OK);
        return 1;
    case (DWORD)CRYPT_E_REVOKED: case (DWORD)CERT_E_REVOKED: why = X509_V_ERR_CERT_REVOKED; break;
    case (DWORD)TRUST_E_EXPLICIT_DISTRUST: break;
    case (DWORD)CERT_E_EXPIRED:
        why = X509_cmp_current_time(X509_get0_notBefore(leaf)) > 0 ? X509_V_ERR_CERT_NOT_YET_VALID : X509_V_ERR_CERT_HAS_EXPIRED;
        if (own_roots) return X509_verify_cert(of);
        break;
    case (DWORD)CERT_E_WRONG_USAGE:
        why = X509_V_ERR_INVALID_PURPOSE;
        if (own_roots) return X509_verify_cert(of);
        break;
    default:
        why = X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY;
        if (own_roots) return X509_verify_cert(of);
    }
    X509_STORE_CTX_set_error(of, why);
    return 0;
}

static int64_t connect_tcp(const char *host, int port, int64_t end, SOCKET *out_sock, int64_t *domain, int64_t *code, char *why, size_t room) {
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
        snprintf(why, room, "failed to lookup address information (%d)", gai);
        return RQ_FAILED;
    }

    int last_err = WSAECONNREFUSED;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        SOCKET s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) { last_err = WSAGetLastError(); continue; }
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        int rc = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        if (rc == 0) {
            freeaddrinfo(res);
            *out_sock = s;
            return 1;
        }
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
            last_err = err;
            closesocket(s);
            continue;
        }
        int64_t w = wait_sock_rw(s, false, true, true, end);
        if (w < 0) {
            closesocket(s);
            freeaddrinfo(res);
            return w;
        }
        int so_err = 0;
        int slen = sizeof so_err;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&so_err, &slen) == 0 && so_err == 0) {
            freeaddrinfo(res);
            *out_sock = s;
            return 1;
        }
        last_err = so_err ? so_err : WSAECONNREFUSED;
        closesocket(s);
    }
    freeaddrinfo(res);
    *domain = RQ_BY_SYSTEM;
    *code = last_err;
    format_wsa_err(last_err, why, room);
    return RQ_FAILED;
}

static int64_t proxy_connect(SOCKET s, const char *to, int port, const char *user, const char *password,
                             int64_t end, int64_t *domain, int64_t *code, char *why, size_t room) {
    size_t req_len = 0;
    char *req = rq_build_connect(to, port, user, password, &req_len);
    size_t sent = 0;
    while (sent < req_len) {
        int n = send(s, req + sent, (int)(req_len - sent), 0);
        if (n > 0) { sent += (size_t)n; continue; }
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAEINTR) {
            int64_t w = wait_sock_rw(s, false, true, false, end);
            if (w < 0) { OPENSSL_cleanse(req, req_len); free(req); return w; }
            continue;
        }
        OPENSSL_cleanse(req, req_len);
        free(req);
        *domain = RQ_BY_SYSTEM;
        *code = e;
        format_wsa_err(e, why, room);
        return RQ_FAILED;
    }
    OPENSSL_cleanse(req, req_len);
    free(req);

    char resp[8192];
    size_t rlen = 0;
    while (rlen + 1 < sizeof resp) {
        int n = recv(s, resp + rlen, 1, 0);
        if (n == 1) {
            ++rlen;
            resp[rlen] = 0;
            if (rlen >= 4 && memcmp(resp + rlen - 4, "\r\n\r\n", 4) == 0) break;
            continue;
        }
        if (n == 0) {
            *domain = RQ_BY_SYSTEM;
            *code = WSAECONNRESET;
            snprintf(why, room, "proxy closed connection during CONNECT");
            return RQ_FAILED;
        }
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAEINTR) {
            int64_t w = wait_sock_rw(s, true, false, false, end);
            if (w < 0) return w;
            continue;
        }
        *domain = RQ_BY_SYSTEM;
        *code = e;
        format_wsa_err(e, why, room);
        return RQ_FAILED;
    }
    int status = 0;
    if (sscanf(resp, "HTTP/%*d.%*d %d", &status) != 1 || status < 200 || status >= 300) {
        *domain = RQ_BY_SYSTEM;
        *code = WSAECONNREFUSED;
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
    format_wsa_err(err, c->why, sizeof c->why);
}

static void record_ssl_fail(Conn *c) {
    if (c->failed) return;
    c->failed = true;
    rq_explain_ssl(c->ssl, &c->domain, &c->code, c->why, sizeof c->why);
}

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
            int wsa = WSAGetLastError();
            if (se == SSL_ERROR_SYSCALL && wsa) record_sys_fail(c, wsa);
            else record_ssl_fail(c);
            return -1;
        } else {
            int chunk = rem > 65536 ? 65536 : (int)rem;
            int n = send(c->sock, (const char *)(c->out + c->out_pos), chunk, 0);
            if (n > 0) { c->out_pos += (size_t)n; continue; }
            int e = WSAGetLastError();
            if (n < 0 && (e == WSAEWOULDBLOCK || e == WSAEINTR)) {
                *want_write = true;
                return 0;
            }
            record_sys_fail(c, n < 0 ? e : WSAECONNRESET);
            return -1;
        }
    }
    c->out_pos = c->out_len = 0;
    return 1;
}

int64_t clk_rq_open(Str to, int64_t port, bool tls, Str host, Vec *roots, Str proxy, int64_t proxy_port,
                    Str proxy_user, Str proxy_password, int64_t end, int64_t *domain, int64_t *code, Str *why) {
    ensure_wsa();
    *domain = RQ_BY_SYSTEM;
    *code = WSAEINVAL;
    if (!to.len || !rq_valid_str(to) || !rq_valid_str(host) || !rq_valid_str(proxy) ||
        !rq_valid_str(proxy_user) || !rq_valid_str(proxy_password)) return RQ_FAILED;

    char *to_s = rq_dup_str(to);
    char *host_s = rq_dup_str(host);
    char *proxy_s = rq_dup_str(proxy);
    char *user_s = rq_dup_str(proxy_user);
    char *pass_s = rq_dup_str(proxy_password);
    char err_why[512] = {0};

    SOCKET s = INVALID_SOCKET;
    int64_t rc = connect_tcp(proxy.len ? proxy_s : to_s, (int)(proxy.len ? proxy_port : port), end, &s, domain, code, err_why, sizeof err_why);
    if (rc > 0 && proxy.len) {
        rc = proxy_connect(s, to_s, (int)port, user_s, pass_s, end, domain, code, err_why, sizeof err_why);
    }
    OPENSSL_cleanse(pass_s, strlen(pass_s));
    free(pass_s);
    free(user_s);
    free(proxy_s);
    free(to_s);

    if (rc <= 0) {
        if (s != INVALID_SOCKET) closesocket(s);
        free(host_s);
        if (rc == RQ_FAILED) rq_set_text(why, err_why);
        return rc;
    }

    Conn *c = rq_need(calloc(1, sizeof *c));
    c->sock = s;

    if (tls) {
        c->ctx = rq_make_ssl_ctx(roots, NULL);
        if (c->ctx) SSL_CTX_set_cert_verify_callback(c->ctx, verify_chain, roots && roots->len ? c : NULL);
        if (!c->ctx) {
            free(host_s); closesocket(c->sock); free(c);
            *domain = RQ_BY_TLS; *code = 1; rq_set_text(why, "SSL_CTX_new failed");
            return RQ_FAILED;
        }
        c->ssl = SSL_new(c->ctx);
        if (!c->ssl) {
            free(host_s); SSL_CTX_free(c->ctx); closesocket(c->sock); free(c);
            *domain = RQ_BY_TLS; *code = 1; rq_set_text(why, "SSL_new failed");
            return RQ_FAILED;
        }
        uint8_t ip_bytes[16];
        size_t ip_len = inet_pton(AF_INET, host_s, ip_bytes) == 1 ? 4 :
                        inet_pton(AF_INET6, host_s, ip_bytes) == 1 ? 16 : 0;
        if (!rq_configure_ssl_host(c->ssl, host_s, ip_bytes, ip_len) || SSL_set_fd(c->ssl, (int)c->sock) != 1) {
            free(host_s); SSL_free(c->ssl); SSL_CTX_free(c->ctx); closesocket(c->sock); free(c);
            *domain = RQ_BY_TLS; *code = 1; rq_set_text(why, "TLS host configuration failed");
            return RQ_FAILED;
        }
        for (;;) {
            ERR_clear_error();
            int r = SSL_connect(c->ssl);
            if (r == 1) break;
            int se = SSL_get_error(c->ssl, r);
            if (se == SSL_ERROR_WANT_READ || se == SSL_ERROR_WANT_WRITE) {
                int64_t w = wait_sock_rw(c->sock, se == SSL_ERROR_WANT_READ, se == SSL_ERROR_WANT_WRITE, false, end);
                if (w < 0) {
                    free(host_s); SSL_free(c->ssl); SSL_CTX_free(c->ctx); closesocket(c->sock); free(c);
                    return w;
                }
                continue;
            }
            int wsa = WSAGetLastError();
            if (se == SSL_ERROR_SYSCALL && wsa && SSL_get_verify_result(c->ssl) == X509_V_OK) {
                *domain = RQ_BY_SYSTEM;
                *code = wsa;
                format_wsa_err(wsa, err_why, sizeof err_why);
            } else {
                rq_explain_ssl(c->ssl, domain, code, err_why, sizeof err_why);
            }
            free(host_s); SSL_free(c->ssl); SSL_CTX_free(c->ctx); closesocket(c->sock); free(c);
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
                int64_t w = wait_sock_rw(c->sock, (se == SSL_ERROR_WANT_READ) || wr_out, (se == SSL_ERROR_WANT_WRITE) || ww_out, false, end);
                if (w < 0) { free(tmp); return w; }
                continue;
            }
            int wsa = WSAGetLastError();
            if (se == SSL_ERROR_SYSCALL && wsa == 0 && n == 0) { free(tmp); return 0; }
            if (se == SSL_ERROR_SYSCALL && wsa) record_sys_fail(c, wsa);
            else record_ssl_fail(c);
            free(tmp);
            *domain = c->domain; *code = c->code; rq_set_text(why, c->why);
            return RQ_FAILED;
        } else {
            int chunk = cap_read > 65536 ? 65536 : (int)cap_read;
            int n = recv(c->sock, (char *)tmp, chunk, 0);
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
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK || e == WSAEINTR) {
                int64_t w = wait_sock_rw(c->sock, true, ww_out, false, end);
                if (w < 0) { free(tmp); return w; }
                continue;
            }
            record_sys_fail(c, e);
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
    if (c->sock != INVALID_SOCKET) closesocket(c->sock);
    free(c->out);
    free(c);
}
