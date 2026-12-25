extern void clack_free(void *);
/* One connection to a server, plain or with TLS, through Network.framework. libcurl, which Clack's own HTTP uses, comes with a
 * LibreSSL on macOS that has no hybrid ML-KEM; Network.framework offers X25519MLKEM768 and AES-256 first by itself.
 *
 * Network.framework answers on a queue of its own. Each answer is noted under the lock and a byte goes into a pipe, and the
 * caller waits for that pipe with the runtime's clack_wait_fd, so that task::timeout and abort() end a wait here as well. */
#define __STDC_WANT_LIB_EXT1__ 1
#include <Network/Network.h>
#include <Security/Security.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The layouts of a Clack String and Vec (clack_rt.h). */
typedef struct { char *data; size_t len, cap; } Str;
typedef struct { uint8_t *data; size_t len, cap, elem_size; } Vec;

/* clack_rt.c: false when the task was stopped or the time is up. */
bool clack_wait_fd(int fd, bool for_write, int64_t timeout_ms);

enum { TIMEOUT = -1, FAILED = -2, STOPPED = -3 };
/* Who found the fault, for `domain`. */
enum { BY_SYSTEM = 1, BY_DNS = 2, BY_TLS = 3, BY_CERTIFICATE = 4 };

typedef struct Conn {
    nw_connection_t nw;
    pthread_mutex_t lock;
    atomic_int owners;       /* the caller, and Network.framework until it says "cancelled" */
    int wake[2];
    bool ready, failed, reading, ended;
    int64_t domain, code;
    char why[512];
    uint8_t *in;             /* what has arrived and was not taken yet */
    size_t in_len;
} Conn;

int64_t clk_rq_now(void) { return (int64_t)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000); }

static void *need(void *p) {
    if (!p) abort();
    return p;
}

static void set_text(Str *out, const char *text) {
    size_t n = strlen(text);
    if (out->cap) clack_free(out->data);
    if (!n) { *out = (Str){"", 0, 0}; return; }
    *out = (Str){memcpy(need(malloc(n + 1)), text, n + 1), n, n};
}

static void leave(Conn *c) {
    if (atomic_fetch_sub(&c->owners, 1) != 1) return;
    if (c->nw) nw_release(c->nw);
    close(c->wake[0]);
    close(c->wake[1]);
    pthread_mutex_destroy(&c->lock);
    free(c->in);
    free(c);
}

/* With the lock held or not: the pipe does not block, and one byte in it is as good as many. */
static void tell(Conn *c) {
    ssize_t n = write(c->wake[1], "", 1);
    (void)n;
}

/* The words of the system, without the numbers that CFError puts around them. */
static void explain(CFErrorRef error, char *out, size_t room) {
    out[0] = 0;
    CFStringRef text = error ? CFErrorCopyDescription(error) : NULL;
    if (text) {
        if (!CFStringGetCString(text, out, (CFIndex)room, kCFStringEncodingUTF8)) out[0] = 0;
        CFRelease(text);
    }
}

static void fail(Conn *c, nw_error_t error) {
    if (c->failed) return;
    c->failed = true;
    if (!error) { c->domain = BY_SYSTEM; c->code = ECONNABORTED; return; }
    nw_error_domain_t d = nw_error_get_error_domain(error);
    c->domain = d == nw_error_domain_dns ? BY_DNS : d == nw_error_domain_tls ? BY_TLS : BY_SYSTEM;
    c->code = nw_error_get_error_code(error);
    if (c->domain == BY_SYSTEM) { strerror_r((int)c->code, c->why, sizeof c->why); return; }
    CFErrorRef e = nw_error_copy_cf_error(error);
    explain(e, c->why, sizeof c->why);
    if (e) CFRelease(e);
}

/* Until `done`, which is looked at with the lock held, or something ends the wait. */
static int64_t wait_until(Conn *c, bool (*done)(Conn *), int64_t end) {
    for (;;) {
        pthread_mutex_lock(&c->lock);
        bool yes = done(c);
        pthread_mutex_unlock(&c->lock);
        if (yes) return 1;
        int64_t now = clk_rq_now(), left = end < 0 ? 3600000 : end - now;   /* without an end: an hour, and then again */
        if (left <= 0) return TIMEOUT;
        if (!clack_wait_fd(c->wake[0], false, left)) {
            if (clk_rq_now() - now + 2 < left) return STOPPED;
            if (end >= 0) return TIMEOUT;
        }
        char bytes[64];
        while (read(c->wake[0], bytes, sizeof bytes) > 0) {}
    }
}

static bool is_open(Conn *c) { return c->ready || c->failed; }
static bool has_input(Conn *c) { return c->in_len || c->ended || c->failed; }

static bool is_address(const char *host) {
    struct in_addr v4;
    struct in6_addr v6;
    return inet_pton(AF_INET, host, &v4) == 1 || inet_pton(AF_INET6, host, &v6) == 1;
}

/* The names rustls has for these. */
static const char *verdict_name(CFIndex code) {
    switch (code) {
    case errSecNotTrusted: case errSecCreateChainFailed: return "UnknownIssuer";
    case errSecHostNameMismatch: return "NotValidForName";
    case errSecCertificateExpired: return "Expired";
    case errSecCertificateNotValidYet: return "NotValidYet";
    case errSecCertificateRevoked: return "Revoked";
    default: return NULL;
    }
}

/* `roots`: certificates (DER) one after the other, each after its length in four bytes, trusted beside the system's. */
static CFArrayRef read_roots(const Vec *roots) {
    if (!roots->len) return NULL;
    CFMutableArrayRef all = need(CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks));
    for (size_t i = 0; i + 4 <= roots->len;) {
        const uint8_t *p = roots->data + i;
        size_t n = (size_t)p[0] << 24 | (size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3];
        i += 4;
        if (n > roots->len - i) break;
        CFDataRef der = need((void *)CFDataCreate(NULL, roots->data + i, (CFIndex)n));
        SecCertificateRef one = SecCertificateCreateWithData(NULL, der);
        CFRelease(der);
        if (one) { CFArrayAppendValue(all, one); CFRelease(one); }
        i += n;
    }
    return all;
}

bool clk_rq_is_certificate(Vec *der) {
    CFDataRef data = need((void *)CFDataCreate(NULL, der->data, (CFIndex)der->len));
    SecCertificateRef one = SecCertificateCreateWithData(NULL, data);
    CFRelease(data);
    if (one) CFRelease(one);
    return one != NULL;
}

typedef struct { CFArrayRef roots; SecPolicyRef policy; int64_t code; char why[512]; } Verdict;

/* Owned by the connection's serial dispatch queue: freed only after the connection, its TLS verify block,
 * and every block enqueued on that queue have all finished and released the queue. */
static void free_verdict(void *ctx) {
    Verdict *v = ctx;
    if (!v) return;
    if (v->roots) CFRelease(v->roots);
    if (v->policy) CFRelease(v->policy);
    free(v);
}

static nw_parameters_t parameters(bool tls, const char *host, Verdict *verdict, dispatch_queue_t queue) {
    nw_parameters_configure_protocol_block_t secure = NW_PARAMETERS_DISABLE_PROTOCOL;
    if (tls) secure = ^(nw_protocol_options_t options) {
        sec_protocol_options_t o = nw_tls_copy_sec_protocol_options(options);
        sec_protocol_options_set_min_tls_protocol_version(o, tls_protocol_version_TLSv12);
        /* TLS 1.3 keeps its own three, AES-256 first. For 1.2 only these, all with forward secrecy. */
        const tls_ciphersuite_t suites[] = {
            tls_ciphersuite_AES_256_GCM_SHA384, tls_ciphersuite_CHACHA20_POLY1305_SHA256,
            tls_ciphersuite_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384, tls_ciphersuite_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
            tls_ciphersuite_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, tls_ciphersuite_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256};
        for (size_t i = 0; i < sizeof suites / sizeof *suites; ++i) sec_protocol_options_append_tls_ciphersuite(o, suites[i]);
        if (!is_address(host)) sec_protocol_options_set_tls_server_name(o, host);
        sec_protocol_options_add_tls_application_protocol(o, "http/1.1");
        /* A resumed session is not checked again, so one that own roots made possible is never kept. */
        if (verdict->roots) {
            sec_protocol_options_set_tls_resumption_enabled(o, false);
            sec_protocol_options_set_tls_tickets_enabled(o, false);
        }
        sec_protocol_options_set_verify_block(o, ^(sec_protocol_metadata_t metadata, sec_trust_t peer, sec_protocol_verify_complete_t done) {
            (void)metadata;
            SecTrustRef trust = sec_trust_copy_ref(peer);
            CFErrorRef error = NULL;
            bool good = trust && SecTrustSetPolicies(trust, verdict->policy) == errSecSuccess;
            if (good && verdict->roots)
                good = SecTrustSetAnchorCertificates(trust, verdict->roots) == errSecSuccess &&
                       SecTrustSetAnchorCertificatesOnly(trust, false) == errSecSuccess;
            good = good && SecTrustEvaluateWithError(trust, &error);
            if (!good) {
                CFIndex code = error ? CFErrorGetCode(error) : errSecInternalComponent;
                const char *name = verdict_name(code);
                if (name) strlcpy(verdict->why, name, sizeof verdict->why);
                else explain(error, verdict->why, sizeof verdict->why);
                verdict->code = code ? code : errSecInternalComponent;
            }
            if (error) CFRelease(error);
            if (trust) CFRelease(trust);
            done(good);
        }, queue);
        sec_release(o);
    };
    return nw_parameters_create_secure_tcp(secure, ^(nw_protocol_options_t options) { nw_tcp_options_set_no_delay(options, true); });
}

/* A Clack text can be a part of a longer one, so it does not have to end in a 0. */
static void let_go(char **s) { free(*s); }
static void wipe_go(char **s) {
    if (*s) {
        size_t n = strlen(*s);
        if (n) memset_s(*s, n, 0, n);
        free(*s);
    }
}
#define C_TEXT(name, from) __attribute__((cleanup(let_go))) char *name = need(strndup((from).len ? (from).data : "", (from).len))
#define C_SECRET(name, from) __attribute__((cleanup(wipe_go))) char *name = need(strndup((from).len ? (from).data : "", (from).len))

/* A connected Conn as a number, or TIMEOUT, FAILED or STOPPED. `to` is the name or address to connect to, `host` the one the
 * certificate has to be for. `proxy` is empty or the name of an HTTP proxy that is asked with CONNECT. */
int64_t clk_rq_open(Str to, int64_t port, bool tls, Str host, Vec *roots, Str proxy, int64_t proxy_port, Str proxy_user, Str proxy_password,
                    int64_t end, int64_t *domain, int64_t *code, Str *why) {
    *domain = BY_SYSTEM;
    *code = EINVAL;
    if (!to.len || memchr(to.data, 0, to.len) || (host.len && memchr(host.data, 0, host.len)) ||
        (proxy.len && memchr(proxy.data, 0, proxy.len)) ||
        (proxy_user.len && memchr(proxy_user.data, 0, proxy_user.len)) ||
        (proxy_password.len && memchr(proxy_password.data, 0, proxy_password.len))) return FAILED;
    C_TEXT(to_name, to); C_TEXT(host_name, host); C_TEXT(proxy_name, proxy); C_TEXT(user, proxy_user); C_SECRET(password, proxy_password);
    Conn *c = need(calloc(1, sizeof *c));
    if (pipe(c->wake)) { *code = errno; free(c); return FAILED; }
    for (int i = 0; i < 2; ++i) { fcntl(c->wake[i], F_SETFL, O_NONBLOCK); fcntl(c->wake[i], F_SETFD, FD_CLOEXEC); }
    pthread_mutex_init(&c->lock, NULL);
    atomic_init(&c->owners, 1);
    dispatch_queue_t queue = dispatch_queue_create("clack.reqwest", DISPATCH_QUEUE_SERIAL);
    Verdict *verdict = NULL;
    if (tls) {
        verdict = need(calloc(1, sizeof *verdict));
        CFStringRef name = need((void *)CFStringCreateWithCString(NULL, host_name, kCFStringEncodingUTF8));
        verdict->policy = need(SecPolicyCreateSSL(true, name));
        CFRelease(name);
        verdict->roots = read_roots(roots);
        dispatch_set_context(queue, verdict);
        dispatch_set_finalizer_f(queue, free_verdict);
    }
    char number[16];
    snprintf(number, sizeof number, "%d", (int)port);
    nw_parameters_t how = parameters(tls, host_name, verdict, queue);
    if (proxy.len) {
        char at[16];
        snprintf(at, sizeof at, "%d", (int)proxy_port);
        nw_endpoint_t via = nw_endpoint_create_host(proxy_name, at);
        nw_proxy_config_t config = nw_proxy_config_create_http_connect(via, NULL);
        if (proxy_user.len) nw_proxy_config_set_username_and_password(config, user, password);
        nw_privacy_context_t context = nw_privacy_context_create("clack.reqwest");
        nw_privacy_context_add_proxy(context, config);
        nw_parameters_set_privacy_context(how, context);
        nw_release(context);
        nw_release(config);
        nw_release(via);
    } else {
        nw_parameters_set_prefer_no_proxy(how, true);   /* as the crate here, which does not look at the system's proxies */
    }
    nw_endpoint_t endpoint = nw_endpoint_create_host(to_name, number);
    c->nw = nw_connection_create(endpoint, how);
    nw_release(endpoint);
    nw_release(how);
    if (!c->nw) { dispatch_release(queue); leave(c); return FAILED; }
    atomic_fetch_add(&c->owners, 1);
    nw_connection_set_queue(c->nw, queue);
    nw_connection_set_state_changed_handler(c->nw, ^(nw_connection_state_t state, nw_error_t error) {
        pthread_mutex_lock(&c->lock);
        if (state == nw_connection_state_ready) c->ready = true;
        /* "waiting" would try again when the network changes; the crate reports the failure at once. */
        if (state == nw_connection_state_failed || (state == nw_connection_state_waiting && error)) {
            fail(c, error);
            if (verdict && verdict->code) {
                c->domain = BY_CERTIFICATE;
                c->code = verdict->code;
                strlcpy(c->why, verdict->why, sizeof c->why);
            }
        }
        if (state == nw_connection_state_cancelled) fail(c, NULL);
        pthread_mutex_unlock(&c->lock);
        tell(c);
        if (state == nw_connection_state_cancelled) leave(c);
    });
    nw_connection_start(c->nw);
    dispatch_release(queue);
    int64_t got = wait_until(c, is_open, end);
    pthread_mutex_lock(&c->lock);
    if (got > 0 && c->failed) {
        got = FAILED;
        *domain = c->domain;
        *code = c->code;
        set_text(why, c->why);
    }
    pthread_mutex_unlock(&c->lock);
    if (got > 0) return (int64_t)(intptr_t)c;
    nw_connection_cancel(c->nw);
    leave(c);
    return got;
}

/* Sends without waiting: a server may answer before it has read everything, and a fault shows when the answer is read. */
void clk_rq_send(int64_t handle, Vec *bytes) {
    Conn *c = (Conn *)(intptr_t)handle;
    dispatch_data_t data = dispatch_data_create(bytes->data, bytes->len, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    atomic_fetch_add(&c->owners, 1);
    nw_connection_send(c->nw, data, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, true, ^(nw_error_t error) {
        if (error) {
            pthread_mutex_lock(&c->lock);
            fail(c, error);
            pthread_mutex_unlock(&c->lock);
            tell(c);
        }
        leave(c);
    });
    dispatch_release(data);
}

static void ask(Conn *c, uint32_t most) {
    atomic_fetch_add(&c->owners, 1);
    nw_connection_receive(c->nw, 1, most, ^(dispatch_data_t content, nw_content_context_t context, bool complete, nw_error_t error) {
        pthread_mutex_lock(&c->lock);
        c->reading = false;
        if (content) {
            size_t n = dispatch_data_get_size(content);
            c->in = need(realloc(c->in, c->in_len + n));
            dispatch_data_apply(content, ^bool(dispatch_data_t region, size_t at, const void *from, size_t size) {
                (void)region;
                memcpy(c->in + c->in_len + at, from, size);
                return true;
            });
            c->in_len += n;
        }
        if (complete && (!context || nw_content_context_get_is_final(context))) c->ended = true;
        if (error) fail(c, error);
        pthread_mutex_unlock(&c->lock);
        tell(c);
        leave(c);
    });
}

/* Puts what has arrived, at most `most` bytes at a time, at the end of `out`. Gives their number, 0 at the end, or as clk_rq_open. */
int64_t clk_rq_read(int64_t handle, int64_t most, int64_t end, Vec *out, int64_t *domain, int64_t *code, Str *why) {
    Conn *c = (Conn *)(intptr_t)handle;
    pthread_mutex_lock(&c->lock);
    if (!has_input(c) && !c->reading) { c->reading = true; ask(c, (uint32_t)most); }
    pthread_mutex_unlock(&c->lock);
    int64_t got = wait_until(c, has_input, end);
    if (got < 0) return got;
    pthread_mutex_lock(&c->lock);
    if (c->in_len) {
        if (out->cap - out->len < c->in_len) {
            size_t room = out->len + c->in_len;
            uint8_t *grown = need(malloc(room));
            if (out->len) memcpy(grown, out->data, out->len);
            if (out->cap) clack_free(out->data);
            out->data = grown;
            out->cap = room;
        }
        if (!out->elem_size) out->elem_size = 1;
        memcpy(out->data + out->len, c->in, c->in_len);
        out->len += c->in_len;
        got = (int64_t)c->in_len;
        c->in_len = 0;
        free(c->in);
        c->in = NULL;
    } else if (c->ended) {
        got = 0;
    } else {
        got = FAILED;
        *domain = c->domain;
        *code = c->code;
        set_text(why, c->why);
    }
    pthread_mutex_unlock(&c->lock);
    return got;
}

/* 0x0304 for TLS 1.3, 0 for none; and the cipher suite. For the tests. */
int64_t clk_rq_tls(int64_t handle, bool suite) {
    Conn *c = (Conn *)(intptr_t)handle;
    nw_protocol_definition_t tls = nw_protocol_copy_tls_definition();
    nw_protocol_metadata_t metadata = nw_connection_copy_protocol_metadata(c->nw, tls);
    nw_release(tls);
    if (!metadata) return 0;
    sec_protocol_metadata_t m = nw_tls_copy_sec_protocol_metadata(metadata);
    int64_t got = suite ? sec_protocol_metadata_get_negotiated_tls_ciphersuite(m) : sec_protocol_metadata_get_negotiated_tls_protocol_version(m);
    sec_release(m);
    nw_release(metadata);
    return got;
}

void clk_rq_close(int64_t handle) {
    Conn *c = (Conn *)(intptr_t)handle;
    nw_connection_cancel(c->nw);
    leave(c);
}

/* The 4 or 16 bytes of an address, for NO_PROXY. */
bool clk_rq_address(Str text, Vec *out) {
    uint8_t bytes[16];
    char s[64];
    if (!text.len || text.len >= sizeof s || memchr(text.data, 0, text.len)) return false;
    memcpy(s, text.data, text.len);
    s[text.len] = 0;
    size_t n = inet_pton(AF_INET, s, bytes) == 1 ? 4 : inet_pton(AF_INET6, s, bytes) == 1 ? 16 : 0;
    if (!n) return false;
    if (out->cap) clack_free(out->data);
    *out = (Vec){memcpy(need(malloc(n)), bytes, n), n, n, 1};
    return true;
}
