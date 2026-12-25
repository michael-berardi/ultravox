/* Shared OpenSSL 3.5 LTS helpers for transport_linux.c and transport_windows.c.
 * TLS 1.2+ only, AES-256-GCM / ChaCha20-Poly1305 first, OpenSSL 3.5 default groups
 * (X25519MLKEM768 first), ALPN http/1.1, strict peer certificate & hostname/IP check. */
#ifndef CLK_RQ_TLS_OPENSSL_H
#define CLK_RQ_TLS_OPENSSL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

extern void *clack_alloc(size_t n);
extern void clack_free(void *p);

typedef struct { char *data; size_t len, cap; } Str;
typedef struct { uint8_t *data; size_t len, cap, elem_size; } Vec;

enum { RQ_TIMEOUT = -1, RQ_FAILED = -2, RQ_STOPPED = -3 };
enum { RQ_BY_SYSTEM = 1, RQ_BY_DNS = 2, RQ_BY_TLS = 3, RQ_BY_CERTIFICATE = 4 };

static void *rq_need(void *p) {
    if (!p) abort();
    return p;
}

static void rq_set_text(Str *out, const char *text) {
    size_t n = text ? strlen(text) : 0;
    if (out->cap) clack_free(out->data);
    if (!n) { *out = (Str){"", 0, 0}; return; }
    char *copy = rq_need(clack_alloc(n + 1));
    memcpy(copy, text, n + 1);
    *out = (Str){copy, n, n};
}

static char *rq_dup_str(Str s) {
    char *p = rq_need(malloc(s.len + 1));
    if (s.len) memcpy(p, s.data, s.len);
    p[s.len] = 0;
    return p;
}

static bool rq_valid_str(Str s) { return !s.len || !memchr(s.data, 0, s.len); }

/* Map OpenSSL X509_V_ERR_* codes to the rustls certificate verdict names used by reqwest. */
static const char *rq_cert_verdict(long vr) {
    switch (vr) {
    case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT:
    case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN:
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT:
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY:
    case X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE:
    case X509_V_ERR_CERT_UNTRUSTED:
    case X509_V_ERR_CERT_REJECTED:
        return "UnknownIssuer";
    case X509_V_ERR_HOSTNAME_MISMATCH:
    case X509_V_ERR_IP_ADDRESS_MISMATCH:
        return "NotValidForName";
    case X509_V_ERR_CERT_HAS_EXPIRED:
        return "Expired";
    case X509_V_ERR_CERT_NOT_YET_VALID:
        return "NotValidYet";
    case X509_V_ERR_CERT_REVOKED:
        return "Revoked";
    default:
        return X509_verify_cert_error_string(vr);
    }
}

static void rq_explain_ssl(SSL *ssl, int64_t *domain, int64_t *code, char *why, size_t room) {
    long vr = ssl ? SSL_get_verify_result(ssl) : X509_V_OK;
    if (vr != X509_V_OK) {
        *domain = RQ_BY_CERTIFICATE;
        *code = vr;
        snprintf(why, room, "%s", rq_cert_verdict(vr));
        ERR_clear_error();
        return;
    }
    unsigned long e = ERR_get_error();
    *domain = RQ_BY_TLS;
    *code = (int64_t)e;
    if (e) {
        ERR_error_string_n(e, why, room);
    } else {
        snprintf(why, room, "TLS handshake or I/O failed");
    }
    ERR_clear_error();
}

/* Add length-prefixed DER certificates (4-byte big-endian length + DER) to an X509_STORE. */
static void rq_add_custom_roots(X509_STORE *store, const Vec *roots) {
    if (!store || !roots || !roots->len) return;
    for (size_t i = 0; i + 4 <= roots->len;) {
        const uint8_t *p = roots->data + i;
        size_t n = ((size_t)p[0] << 24) | ((size_t)p[1] << 16) | ((size_t)p[2] << 8) | (size_t)p[3];
        i += 4;
        if (n > roots->len - i) break;
        const unsigned char *der = roots->data + i;
        X509 *cert = d2i_X509(NULL, &der, (long)n);
        if (cert) {
            X509_STORE_add_cert(store, cert);
            X509_free(cert);
        }
        i += n;
    }
    ERR_clear_error();
}

static bool rq_is_cert_der(const Vec *der) {
    if (!der || !der->len) return false;
    const unsigned char *p = der->data;
    X509 *cert = d2i_X509(NULL, &p, (long)der->len);
    ERR_clear_error();
    if (!cert) return false;
    X509_free(cert);
    return true;
}

/* Base64 encode for Proxy-Authorization: Basic. Caller wipes & frees returned string. */
static char *rq_base64_basic(const char *user, const char *password) {
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t ulen = strlen(user), plen = strlen(password);
    size_t raw_len = ulen + 1 + plen;
    uint8_t *raw = rq_need(malloc(raw_len));
    memcpy(raw, user, ulen);
    raw[ulen] = ':';
    memcpy(raw + ulen + 1, password, plen);

    size_t out_len = ((raw_len + 2) / 3) * 4;
    char *out = rq_need(malloc(out_len + 1));
    size_t j = 0;
    for (size_t i = 0; i < raw_len; i += 3) {
        uint32_t v = ((uint32_t)raw[i] << 16) |
                     (i + 1 < raw_len ? ((uint32_t)raw[i + 1] << 8) : 0) |
                     (i + 2 < raw_len ? (uint32_t)raw[i + 2] : 0);
        out[j++] = B64[(v >> 18) & 63];
        out[j++] = B64[(v >> 12) & 63];
        out[j++] = (i + 1 < raw_len) ? B64[(v >> 6) & 63] : '=';
        out[j++] = (i + 2 < raw_len) ? B64[v & 63] : '=';
    }
    out[j] = 0;
    OPENSSL_cleanse(raw, raw_len);
    free(raw);
    return out;
}

/* Format HTTP CONNECT request. Caller wipes & frees returned buffer. */
static char *rq_build_connect(const char *to, int port, const char *user, const char *password, size_t *out_len) {
    bool is_v6 = strchr(to, ':') != NULL;
    char *auth = NULL;
    if (user && *user) auth = rq_base64_basic(user, password ? password : "");
    size_t cap = strlen(to) * 2 + (auth ? strlen(auth) : 0) + 128;
    char *req = rq_need(malloc(cap));
    int n;
    if (auth) {
        n = snprintf(req, cap,
            is_v6 ? "CONNECT [%s]:%d HTTP/1.1\r\nHost: [%s]:%d\r\nProxy-Authorization: Basic %s\r\n\r\n"
                  : "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\nProxy-Authorization: Basic %s\r\n\r\n",
            to, port, to, port, auth);
        OPENSSL_cleanse(auth, strlen(auth));
        free(auth);
    } else {
        n = snprintf(req, cap,
            is_v6 ? "CONNECT [%s]:%d HTTP/1.1\r\nHost: [%s]:%d\r\n\r\n"
                  : "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\n\r\n",
            to, port, to, port);
    }
    *out_len = n > 0 ? (size_t)n : 0;
    return req;
}

/* Configure SSL_CTX with TLS 1.2+, strong ciphers (AES-256-GCM first), default hybrid PQ groups, ALPN http/1.1. */
static SSL_CTX *rq_make_ssl_ctx(const Vec *roots, bool (*load_system_certs)(SSL_CTX *)) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) return NULL;
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
    /* TLS 1.3: AES-256-GCM first, then ChaCha20-Poly1305, then AES-128-GCM. */
    SSL_CTX_set_ciphersuites(ctx, "TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256");
    /* TLS 1.2: forward-secret AEAD suites only, AES-256-GCM first. */
    SSL_CTX_set_cipher_list(ctx, "ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:ECDHE-ECDSA-CHACHA20-POLY1305:ECDHE-RSA-CHACHA20-POLY1305");
    static const unsigned char alpn[] = { 8, 'h','t','t','p','/','1','.','1' };
    SSL_CTX_set_alpn_protos(ctx, alpn, sizeof alpn);
    /* Disable resumption when custom roots are provided so sessions are always verified. */
    if (roots && roots->len) {
        SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF);
        SSL_CTX_set_options(ctx, SSL_OP_NO_TICKET);
    }
    if (load_system_certs) load_system_certs(ctx);
    rq_add_custom_roots(SSL_CTX_get_cert_store(ctx), roots);
    return ctx;
}

/* Configure SNI and hostname/IP verification on an SSL handle. */
static bool rq_configure_ssl_host(SSL *ssl, const char *host, const uint8_t *ip_bytes, size_t ip_len) {
    X509_VERIFY_PARAM *param = SSL_get0_param(ssl);
    if (!param) return false;
    if (ip_len == 4 || ip_len == 16) {
        return X509_VERIFY_PARAM_set1_ip(param, ip_bytes, ip_len) == 1;
    }
    if (SSL_set_tlsext_host_name(ssl, host) != 1) return false;
    X509_VERIFY_PARAM_set_hostflags(param, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    return X509_VERIFY_PARAM_set1_host(param, host, strlen(host)) == 1;
}

static int64_t rq_tls_info(SSL *ssl, bool suite) {
    if (!ssl) return 0;
    if (!suite) return (int64_t)SSL_version(ssl);
    const SSL_CIPHER *c = SSL_get_current_cipher(ssl);
    return c ? (int64_t)SSL_CIPHER_get_protocol_id(c) : 0;
}

#endif
