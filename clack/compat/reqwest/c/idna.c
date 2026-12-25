extern void clack_free(void *);
/* A host name to its ASCII form as the URL standard asks (UTS #46, not transitional, not strict), with the ICU that macOS ships. */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unicode/uidna.h>

typedef struct { char *data; size_t len, cap; } Str;

bool clk_rq_idna(Str name, Str *out) {
    UErrorCode code = U_ZERO_ERROR;
    if (name.len > 4096) return false;
    UIDNA *idna = uidna_openUTS46(UIDNA_CHECK_BIDI | UIDNA_CHECK_CONTEXTJ | UIDNA_NONTRANSITIONAL_TO_ASCII, &code);
    if (U_FAILURE(code)) return false;
    UIDNAInfo info = UIDNA_INFO_INITIALIZER;
    int32_t room = 16384;
    char *ascii = malloc((size_t)room + 1);
    if (!ascii) abort();
    int32_t n = uidna_nameToASCII_UTF8(idna, name.data, (int32_t)name.len, ascii, room, &info, &code);
    uidna_close(idna);
    /* The standard does not check lengths or hyphens (VerifyDnsLength and CheckHyphens are false). */
    const uint32_t ignored = UIDNA_ERROR_EMPTY_LABEL | UIDNA_ERROR_LABEL_TOO_LONG | UIDNA_ERROR_DOMAIN_NAME_TOO_LONG |
                             UIDNA_ERROR_LEADING_HYPHEN | UIDNA_ERROR_TRAILING_HYPHEN | UIDNA_ERROR_HYPHEN_3_4;
    if (U_FAILURE(code) || n < 0 || n > room || (info.errors & ~ignored)) { free(ascii); return false; }
    ascii[n] = 0;
    if (out->cap) clack_free(out->data);
    if (!n) { free(ascii); *out = (Str){"", 0, 0}; return true; }
    *out = (Str){ascii, (size_t)n, (size_t)room};
    return true;
}
