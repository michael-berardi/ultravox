/* UTS #46 ToASCII (non-transitional, CheckBidi, CheckContextJ, VerifyDnsLength=false, CheckHyphens=false)
 * for Linux and Windows, matching macOS ICU (c/idna.c) on the WHATWG URL standard. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "idna_table.h"

extern void *clack_alloc(size_t n);
extern void clack_free(void *p);

typedef struct { char *data; size_t len, cap; } Str;

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MAX_CPS 16384

/* ---- binary searches on idna_table.h ---- */

static const IdnaRange *find_idna(uint32_t cp) {
    size_t lo = 0, hi = ARRAY_LEN(IDNA_RANGES);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cp < IDNA_RANGES[mid].lo) hi = mid;
        else if (cp > IDNA_RANGES[mid].hi) lo = mid + 1;
        else return &IDNA_RANGES[mid];
    }
    return NULL;
}

static uint8_t find_u8(const U8Range *tab, size_t n, uint32_t cp, uint8_t def) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cp < tab[mid].lo) hi = mid;
        else if (cp > tab[mid].hi) lo = mid + 1;
        else return tab[mid].val;
    }
    return def;
}

static bool is_mark(uint32_t cp) {
    size_t lo = 0, hi = ARRAY_LEN(MARK_RANGES);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cp < MARK_RANGES[mid].lo) hi = mid;
        else if (cp > MARK_RANGES[mid].hi) lo = mid + 1;
        else return true;
    }
    return false;
}

static uint8_t get_bidi(uint32_t cp) { return find_u8(BIDI_RANGES, ARRAY_LEN(BIDI_RANGES), cp, BIDI_L); }
static uint8_t get_join(uint32_t cp) { return find_u8(JOIN_RANGES, ARRAY_LEN(JOIN_RANGES), cp, JOIN_NONE); }
static uint8_t get_ccc(uint32_t cp)  { return find_u8(CCC_RANGES, ARRAY_LEN(CCC_RANGES), cp, 0); }

static const DecompEntry *find_decomp(uint32_t cp) {
    size_t lo = 0, hi = ARRAY_LEN(DECOMP_TABLE);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cp < DECOMP_TABLE[mid].cp) hi = mid;
        else if (cp > DECOMP_TABLE[mid].cp) lo = mid + 1;
        else return &DECOMP_TABLE[mid];
    }
    return NULL;
}

static uint32_t find_comp(uint32_t a, uint32_t b) {
    /* Algorithmic Hangul composition (Unicode UAX #15). */
    enum { SBase = 0xAC00, LBase = 0x1100, VBase = 0x1161, TBase = 0x11A7, LCount = 19, VCount = 21, TCount = 28, NCount = 588, SCount = 11172 };
    if (a >= LBase && a < LBase + LCount && b >= VBase && b < VBase + VCount)
        return SBase + ((a - LBase) * VCount + (b - VBase)) * TCount;
    if (a >= SBase && a < SBase + SCount && (a - SBase) % TCount == 0 && b > TBase && b < TBase + TCount)
        return a + (b - TBase);
    size_t lo = 0, hi = ARRAY_LEN(COMP_TABLE);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (a < COMP_TABLE[mid].a || (a == COMP_TABLE[mid].a && b < COMP_TABLE[mid].b)) hi = mid;
        else if (a > COMP_TABLE[mid].a || (a == COMP_TABLE[mid].a && b > COMP_TABLE[mid].b)) lo = mid + 1;
        else return COMP_TABLE[mid].c;
    }
    return 0;
}

/* ---- NFC normalization ---- */

static bool nfc_normalize(const uint32_t *in, size_t in_len, uint32_t *out, size_t *out_len, size_t cap) {
    size_t n = 0;
    enum { SBase = 0xAC00, LBase = 0x1100, VBase = 0x1161, TBase = 0x11A7, TCount = 28, NCount = 588, SCount = 11172 };
    /* 1. Canonical decomposition (NFD). */
    for (size_t i = 0; i < in_len; ++i) {
        uint32_t cp = in[i];
        if (cp >= SBase && cp < SBase + SCount) {
            uint32_t si = cp - SBase;
            uint32_t L = LBase + si / NCount;
            uint32_t V = VBase + (si % NCount) / TCount;
            uint32_t T = si % TCount;
            if (n + (T ? 3 : 2) > cap) return false;
            out[n++] = L;
            out[n++] = V;
            if (T) out[n++] = TBase + T;
            continue;
        }
        const DecompEntry *d = find_decomp(cp);
        if (d) {
            if (n + d->len > cap) return false;
            for (size_t k = 0; k < d->len; ++k) out[n++] = DECOMP_POOL[d->off + k];
        } else {
            if (n + 1 > cap) return false;
            out[n++] = cp;
        }
    }
    /* 2. Canonical ordering by CCC (stable insertion sort within non-starter runs). */
    for (size_t i = 1; i < n; ++i) {
        uint8_t ci = get_ccc(out[i]);
        if (!ci) continue;
        uint32_t cp = out[i];
        size_t j = i;
        while (j > 0) {
            uint8_t prev = get_ccc(out[j - 1]);
            if (prev == 0 || prev <= ci) break;
            out[j] = out[j - 1];
            --j;
        }
        out[j] = cp;
    }
    /* 3. Canonical composition. */
    if (n == 0) { *out_len = 0; return true; }
    size_t starter_idx = 0;
    uint8_t last_ccc = get_ccc(out[0]) ? 255 : 0;
    size_t write = 1;
    for (size_t i = 1; i < n; ++i) {
        uint32_t ch = out[i];
        uint8_t ccc = get_ccc(ch);
        uint32_t comp = (last_ccc == 0 || last_ccc < ccc) ? find_comp(out[starter_idx], ch) : 0;
        if (comp && get_ccc(out[starter_idx]) == 0) {
            out[starter_idx] = comp;
        } else {
            if (ccc == 0) {
                starter_idx = write;
                last_ccc = 0;
            } else {
                last_ccc = ccc;
            }
            out[write++] = ch;
        }
    }
    *out_len = write;
    return true;
}

static bool is_nfc(const uint32_t *cps, size_t len) {
    uint32_t *tmp = malloc((len * 4 + 16) * sizeof(uint32_t));
    if (!tmp) abort();
    size_t out_len = 0;
    bool ok = nfc_normalize(cps, len, tmp, &out_len, len * 4 + 16) && out_len == len &&
              (len == 0 || memcmp(cps, tmp, len * sizeof(uint32_t)) == 0);
    free(tmp);
    return ok;
}

/* ---- Punycode (RFC 3492) ---- */

static uint32_t adapt(uint32_t delta, uint32_t numpoints, bool firsttime) {
    delta = firsttime ? delta / 700 : delta / 2;
    delta += delta / numpoints;
    uint32_t k = 0;
    while (delta > 455) { delta /= 35; k += 36; }
    return k + (36 * delta) / (delta + 38);
}

static int decode_digit(uint32_t cp) {
    if (cp >= 'a' && cp <= 'z') return (int)(cp - 'a');
    if (cp >= 'A' && cp <= 'Z') return (int)(cp - 'A');
    if (cp >= '0' && cp <= '9') return (int)(cp - '0' + 26);
    return -1;
}

static char encode_digit(uint32_t d) {
    return (char)(d < 26 ? 'a' + d : '0' + (d - 26));
}

static bool punycode_decode(const uint32_t *in, size_t in_len, uint32_t *out, size_t *out_len, size_t cap) {
    uint32_t n = 128, bias = 72;
    size_t out_n = 0;
    size_t basic = 0;
    for (size_t j = 0; j < in_len; ++j) if (in[j] == '-') basic = j;
    if (basic > cap) return false;
    for (size_t j = 0; j < basic; ++j) {
        if (in[j] >= 0x80) return false;
        out[out_n++] = in[j];
    }
    size_t idx = basic ? basic + 1 : 0;
    uint32_t i = 0;
    if (idx == in_len) return false; /* empty after delimiter or no non-basic code points */
    while (idx < in_len) {
        uint32_t oldi = i, w = 1;
        for (uint32_t k = 36;; k += 36) {
            if (idx >= in_len) return false;
            int digit = decode_digit(in[idx++]);
            if (digit < 0) return false;
            if ((uint32_t)digit > (UINT32_MAX - i) / w) return false;
            i += (uint32_t)digit * w;
            uint32_t t = k <= bias ? 1 : (k >= bias + 26 ? 26 : k - bias);
            if ((uint32_t)digit < t) break;
            if (w > UINT32_MAX / (36 - t)) return false;
            w *= (36 - t);
        }
        uint32_t out_plus = (uint32_t)(out_n + 1);
        bias = adapt(i - oldi, out_plus, oldi == 0);
        if (i / out_plus > UINT32_MAX - n) return false;
        n += i / out_plus;
        i %= out_plus;
        if (n > 0x10FFFF || (n >= 0xD800 && n <= 0xDFFF) || out_n >= cap) return false;
        memmove(out + i + 1, out + i, (out_n - i) * sizeof(uint32_t));
        out[i] = n;
        ++out_n;
        ++i;
    }
    *out_len = out_n;
    return true;
}

static bool punycode_encode(const uint32_t *in, size_t in_len, char *out, size_t *out_len, size_t cap) {
    uint32_t n = 128, delta = 0, bias = 72;
    size_t h = 0, b = 0, pos = 0;
    for (size_t j = 0; j < in_len; ++j) {
        if (in[j] < 0x80) {
            if (pos >= cap) return false;
            out[pos++] = (char)in[j];
            ++h;
        }
    }
    b = h;
    if (b > 0) {
        if (pos >= cap) return false;
        out[pos++] = '-';
    }
    while (h < in_len) {
        uint32_t m = UINT32_MAX;
        for (size_t j = 0; j < in_len; ++j) if (in[j] >= n && in[j] < m) m = in[j];
        if (m - n > (UINT32_MAX - delta) / (uint32_t)(h + 1)) return false;
        delta += (m - n) * (uint32_t)(h + 1);
        n = m;
        for (size_t j = 0; j < in_len; ++j) {
            if (in[j] < n) {
                if (++delta == 0) return false;
            } else if (in[j] == n) {
                uint32_t q = delta;
                for (uint32_t k = 36;; k += 36) {
                    uint32_t t = k <= bias ? 1 : (k >= bias + 26 ? 26 : k - bias);
                    if (q < t) break;
                    if (pos >= cap) return false;
                    out[pos++] = encode_digit(t + (q - t) % (36 - t));
                    q = (q - t) / (36 - t);
                }
                if (pos >= cap) return false;
                out[pos++] = encode_digit(q);
                bias = adapt(delta, (uint32_t)(h + 1), h == b);
                delta = 0;
                ++h;
            }
        }
        ++delta;
        ++n;
    }
    *out_len = pos;
    return true;
}

/* ---- ContextJ and Bidi checks ---- */

static bool check_contextj(const uint32_t *label, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (label[i] == 0x200C) { /* ZWNJ */
            if (i > 0 && get_ccc(label[i - 1]) == 9) continue;
            bool left = false, right = false;
            for (size_t j = i; j > 0; --j) {
                uint8_t jt = get_join(label[j - 1]);
                if (jt == JOIN_T) continue;
                left = (jt == JOIN_L || jt == JOIN_D);
                break;
            }
            for (size_t j = i + 1; j < len; ++j) {
                uint8_t jt = get_join(label[j]);
                if (jt == JOIN_T) continue;
                right = (jt == JOIN_R || jt == JOIN_D);
                break;
            }
            if (!(left && right)) return false;
        } else if (label[i] == 0x200D) { /* ZWJ */
            if (!(i > 0 && get_ccc(label[i - 1]) == 9)) return false;
        }
    }
    return true;
}

static bool check_bidi_label(const uint32_t *label, size_t len) {
    if (len == 0) return true;
    uint8_t first = get_bidi(label[0]);
    if (first == BIDI_R || first == BIDI_AL) {
        bool has_en = false, has_an = false;
        for (size_t i = 0; i < len; ++i) {
            uint8_t c = get_bidi(label[i]);
            if (c == BIDI_EN) has_en = true;
            if (c == BIDI_AN) has_an = true;
            if (c != BIDI_R && c != BIDI_AL && c != BIDI_AN && c != BIDI_EN &&
                c != BIDI_ES && c != BIDI_CS && c != BIDI_ET && c != BIDI_ON &&
                c != BIDI_BN && c != BIDI_NSM) return false;
        }
        if (has_en && has_an) return false;
        size_t end = len;
        while (end > 0 && get_bidi(label[end - 1]) == BIDI_NSM) --end;
        if (end == 0) return false;
        uint8_t last = get_bidi(label[end - 1]);
        return last == BIDI_R || last == BIDI_AL || last == BIDI_EN || last == BIDI_AN;
    } else if (first == BIDI_L) {
        for (size_t i = 0; i < len; ++i) {
            uint8_t c = get_bidi(label[i]);
            if (c != BIDI_L && c != BIDI_EN && c != BIDI_ES && c != BIDI_CS &&
                c != BIDI_ET && c != BIDI_ON && c != BIDI_BN && c != BIDI_NSM) return false;
        }
        size_t end = len;
        while (end > 0 && get_bidi(label[end - 1]) == BIDI_NSM) --end;
        if (end == 0) return false;
        uint8_t last = get_bidi(label[end - 1]);
        return last == BIDI_L || last == BIDI_EN;
    }
    return false;
}

/* ---- UTF-8 decoding ---- */

static bool decode_utf8(const char *s, size_t len, uint32_t *out, size_t *out_len, size_t cap) {
    size_t n = 0;
    for (size_t i = 0; i < len;) {
        uint8_t b0 = (uint8_t)s[i];
        uint32_t cp;
        size_t need;
        if (b0 < 0x80) { cp = b0; need = 1; }
        else if (b0 >= 0xC2 && b0 <= 0xDF) { cp = b0 & 0x1F; need = 2; }
        else if (b0 >= 0xE0 && b0 <= 0xEF) { cp = b0 & 0x0F; need = 3; }
        else if (b0 >= 0xF0 && b0 <= 0xF4) { cp = b0 & 0x07; need = 4; }
        else return false;
        if (i + need > len) return false;
        for (size_t k = 1; k < need; ++k) {
            uint8_t bk = (uint8_t)s[i + k];
            if ((bk & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (bk & 0x3F);
        }
        if ((need == 3 && cp < 0x800) || (need == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
            (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        if (n >= cap) return false;
        out[n++] = cp;
        i += need;
    }
    *out_len = n;
    return true;
}

static bool label_valid_chars(const uint32_t *label, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        uint32_t cp = label[i];
        if (cp == '.') return false;
        const IdnaRange *r = find_idna(cp);
        if (!r || (r->kind != IDNA_VALID && r->kind != IDNA_DEVIATION)) return false;
    }
    if (len > 0 && is_mark(label[0])) return false;
    return check_contextj(label, len);
}

bool clk_rq_idna(Str name, Str *out) {
    if (name.len > 4096) return false;
    uint32_t *raw = malloc(MAX_CPS * sizeof(uint32_t));
    uint32_t *mapped = malloc(MAX_CPS * sizeof(uint32_t));
    uint32_t *norm = malloc(MAX_CPS * sizeof(uint32_t));
    uint32_t *dec = malloc(MAX_CPS * sizeof(uint32_t));
    char *ascii = malloc(16384 + 1);
    if (!raw || !mapped || !norm || !dec || !ascii) abort();

    bool ok = false;
    size_t raw_len = 0, map_len = 0, norm_len = 0;
    if (!decode_utf8(name.data, name.len, raw, &raw_len, MAX_CPS)) goto done;

    /* 1. Map code points according to UTS #46 (non-transitional). */
    for (size_t i = 0; i < raw_len; ++i) {
        const IdnaRange *r = find_idna(raw[i]);
        if (!r || r->kind == IDNA_DISALLOWED) goto done;
        if (r->kind == IDNA_IGNORED) continue;
        if (r->kind == IDNA_MAPPED) {
            if (map_len + r->len > MAX_CPS) goto done;
            for (size_t k = 0; k < r->len; ++k) mapped[map_len++] = IDNA_MAP_POOL[r->off + k];
        } else {
            if (map_len + 1 > MAX_CPS) goto done;
            mapped[map_len++] = raw[i];
        }
    }

    /* 2. NFC normalize. */
    if (!nfc_normalize(mapped, map_len, norm, &norm_len, MAX_CPS)) goto done;

    /* 3. Split into labels, decode xn-- labels, validate, and track whether domain is Bidi. */
    typedef struct { size_t start, len; bool is_decoded; } Lbl;
    Lbl *lbls = malloc((norm_len + 2) * sizeof(Lbl));
    uint32_t *uni_buf = malloc(MAX_CPS * sizeof(uint32_t));
    if (!lbls || !uni_buf) abort();
    size_t nlbl = 0, uni_pos = 0;
    bool is_bidi_domain = false;

    size_t s = 0;
    for (;;) {
        size_t e = s;
        while (e < norm_len && norm[e] != '.') ++e;
        const uint32_t *lp = norm + s;
        size_t ll = e - s;
        bool is_xn = ll >= 4 && lp[0] == 'x' && lp[1] == 'n' && lp[2] == '-' && lp[3] == '-';
        if (is_xn) {
            for (size_t k = 0; k < ll; ++k) if (lp[k] >= 0x80) { free(lbls); free(uni_buf); goto done; }
            size_t dlen = 0;
            if (!punycode_decode(lp + 4, ll - 4, dec, &dlen, MAX_CPS)) { free(lbls); free(uni_buf); goto done; }
            bool has_non_ascii = false;
            for (size_t k = 0; k < dlen; ++k) if (dec[k] >= 0x80) has_non_ascii = true;
            if (!has_non_ascii || !is_nfc(dec, dlen) || !label_valid_chars(dec, dlen)) {
                free(lbls); free(uni_buf); goto done;
            }
            if (uni_pos + dlen > MAX_CPS) { free(lbls); free(uni_buf); goto done; }
            memcpy(uni_buf + uni_pos, dec, dlen * sizeof(uint32_t));
            lbls[nlbl++] = (Lbl){uni_pos, dlen, true};
            uni_pos += dlen;
        } else {
            if (!label_valid_chars(lp, ll)) { free(lbls); free(uni_buf); goto done; }
            if (uni_pos + ll > MAX_CPS) { free(lbls); free(uni_buf); goto done; }
            if (ll) memcpy(uni_buf + uni_pos, lp, ll * sizeof(uint32_t));
            lbls[nlbl++] = (Lbl){uni_pos, ll, false};
            uni_pos += ll;
        }
        const uint32_t *u = uni_buf + lbls[nlbl - 1].start;
        size_t ul = lbls[nlbl - 1].len;
        for (size_t k = 0; k < ul; ++k) {
            uint8_t bc = get_bidi(u[k]);
            if (bc == BIDI_R || bc == BIDI_AL || bc == BIDI_AN) is_bidi_domain = true;
        }
        if (e == norm_len) break;
        s = e + 1;
    }

    if (is_bidi_domain) {
        for (size_t i = 0; i < nlbl; ++i) {
            if (!check_bidi_label(uni_buf + lbls[i].start, lbls[i].len)) {
                free(lbls); free(uni_buf); goto done;
            }
        }
    }

    /* 4. Encode each label to ASCII (Punycode if non-ASCII). */
    size_t pos = 0;
    for (size_t i = 0; i < nlbl; ++i) {
        if (i > 0) {
            if (pos >= 16384) { free(lbls); free(uni_buf); goto done; }
            ascii[pos++] = '.';
        }
        const uint32_t *u = uni_buf + lbls[i].start;
        size_t ul = lbls[i].len;
        bool has_non_ascii = false;
        for (size_t k = 0; k < ul; ++k) if (u[k] >= 0x80) has_non_ascii = true;
        if (!has_non_ascii) {
            if (pos + ul > 16384) { free(lbls); free(uni_buf); goto done; }
            for (size_t k = 0; k < ul; ++k) ascii[pos++] = (char)u[k];
        } else {
            if (pos + 4 > 16384) { free(lbls); free(uni_buf); goto done; }
            memcpy(ascii + pos, "xn--", 4);
            pos += 4;
            size_t plen = 0;
            if (!punycode_encode(u, ul, ascii + pos, &plen, 16384 - pos)) {
                free(lbls); free(uni_buf); goto done;
            }
            pos += plen;
        }
    }
    free(lbls);
    free(uni_buf);
    ascii[pos] = 0;
    if (out->cap) clack_free(out->data);
    if (!pos) {
        *out = (Str){"", 0, 0};
    } else {
        char *buf = clack_alloc(pos + 1);
        memcpy(buf, ascii, pos + 1);
        *out = (Str){buf, pos, pos};
    }
    ok = true;

done:
    free(raw);
    free(mapped);
    free(norm);
    free(dec);
    free(ascii);
    return ok;
}
