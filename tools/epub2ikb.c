#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ikb/ikb_book.h"
#include "ikb/ikb_chapter.h"
#include "ikb/ikb_codec.h"
#include "ikb_stdio.h"

#ifndef MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES 1
#endif
#include "miniz.h"
#include "stb_image.h"

#define EPUB2IKB_GENERATOR             "epub2ikb/1.0"
#define EPUB2IKB_DEFAULT_IMAGE_WIDTH   640u
#define EPUB2IKB_DEFAULT_MAX_CH_BYTES  524288u
#define EPUB2IKB_INLINE_MAX_W          96u
#define EPUB2IKB_INLINE_MAX_H          72u
#define EPUB2IKB_MAX_QUOTE_TRACK       32u

/* -------------------------------------------------------------------------
 * Dynamic String / Byte Buffer
 * ------------------------------------------------------------------------- */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} str_buf_t;

static bool sb_reserve(str_buf_t *sb, size_t extra) {
    if (extra > SIZE_MAX - sb->len - 1u) {
        return false;
    }
    size_t need = sb->len + extra + 1u;
    if (need <= sb->cap) {
        return true;
    }
    size_t ncap = (sb->cap == 0u) ? 128u : sb->cap;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u) {
            ncap = need;
            break;
        }
        ncap *= 2u;
    }
    char *p = (char *)realloc(sb->data, ncap);
    if (p == NULL) {
        return false;
    }
    sb->data = p;
    sb->cap  = ncap;
    return true;
}

static void sb_clear(str_buf_t *sb) {
    sb->len = 0u;
    if (sb->data != NULL) {
        sb->data[0] = '\0';
    }
}

static bool sb_append(str_buf_t *sb, const void *src, size_t n) {
    if (!sb_reserve(sb, n)) {
        return false;
    }
    if (n > 0u) {
        memcpy(sb->data + sb->len, src, n);
        sb->len += n;
    }
    sb->data[sb->len] = '\0';
    return true;
}

static bool sb_append_cstr(str_buf_t *sb, const char *s) {
    return (s == NULL) ? sb_append(sb, "", 0u) : sb_append(sb, s, strlen(s));
}

static bool sb_append_ch(str_buf_t *sb, char c) {
    return sb_append(sb, &c, 1u);
}

static bool sb_append_utf8_cp(str_buf_t *sb, uint32_t cp) {
    uint8_t u[4];
    size_t n = 0u;
    if (cp <= 0x7Fu) {
        u[0] = (uint8_t)cp;
        n = 1u;
    } else if (cp <= 0x7FFu) {
        u[0] = (uint8_t)(0xC0u | (cp >> 6));
        u[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
        n = 2u;
    } else if (cp <= 0xFFFFu) {
        if (cp >= 0xD800u && cp <= 0xDFFFu) {
            cp = 0xFFFDu;
        }
        u[0] = (uint8_t)(0xE0u | (cp >> 12));
        u[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        u[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
        n = 3u;
    } else if (cp <= 0x10FFFFu) {
        u[0] = (uint8_t)(0xF0u | (cp >> 18));
        u[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
        u[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        u[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
        n = 4u;
    } else {
        return sb_append_utf8_cp(sb, 0xFFFDu);
    }
    return sb_append(sb, u, n);
}

static void sb_free(str_buf_t *sb) {
    free(sb->data);
    memset(sb, 0, sizeof(*sb));
}

static char *dup_cstr_len(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1u);
    if (p == NULL) {
        return NULL;
    }
    if (n > 0u && s != NULL) {
        memcpy(p, s, n);
    }
    p[n] = '\0';
    return p;
}

static char *dup_cstr(const char *s) {
    return (s == NULL) ? dup_cstr_len("", 0u) : dup_cstr_len(s, strlen(s));
}

/* -------------------------------------------------------------------------
 * UTF-8 & ASCII Case-Insensitive String Utilities
 * ------------------------------------------------------------------------- */
static size_t utf8_decode_forgiving(const uint8_t *s, size_t len, uint32_t *out_cp) {
    if (len == 0u) {
        return 0u;
    }
    uint8_t b0 = s[0];
    if (b0 < 0x80u) {
        *out_cp = (uint32_t)b0;
        return 1u;
    }
    if (b0 >= 0xC2u && b0 < 0xE0u) {
        if (len >= 2u && (s[1] & 0xC0u) == 0x80u) {
            *out_cp = (((uint32_t)b0 & 0x1Fu) << 6) | ((uint32_t)s[1] & 0x3Fu);
            return 2u;
        }
    } else if (b0 >= 0xE0u && b0 < 0xF0u) {
        if (len >= 3u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
            uint32_t cp = (((uint32_t)b0 & 0x0Fu) << 12)
                        | (((uint32_t)s[1] & 0x3Fu) << 6)
                        | ((uint32_t)s[2] & 0x3Fu);
            if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                *out_cp = cp;
                return 3u;
            }
        }
    } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
        if (len >= 4u
            && (s[1] & 0xC0u) == 0x80u
            && (s[2] & 0xC0u) == 0x80u
            && (s[3] & 0xC0u) == 0x80u) {
            uint32_t cp = (((uint32_t)b0 & 0x07u) << 18)
                        | (((uint32_t)s[1] & 0x3Fu) << 12)
                        | (((uint32_t)s[2] & 0x3Fu) << 6)
                        | ((uint32_t)s[3] & 0x3Fu);
            if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                *out_cp = cp;
                return 4u;
            }
        }
    }
    *out_cp = 0xFFFDu;
    return 1u;
}

static bool should_strip_non_display_cp(uint32_t cp) {
    /* §4.5 rule 4 & 6: strip source U+FFFC, BOM/ZWNBSP U+FEFF, and non-display zero-width chars,
     * while strictly preserving U+00AD (soft hyphen), U+2028 (soft break), and U+200D (ZWJ). */
    if (cp == 0xFFFCu || cp == 0xFEFFu) {
        return true;
    }
    if (cp == 0x200Bu || cp == 0x200Cu || cp == 0x200Eu || cp == 0x200Fu) {
        return true;
    }
    if (cp >= 0x2060u && cp <= 0x2064u) {
        return true;
    }
    return false;
}

static size_t utf8_safe_prefix_len(const char *s, size_t len, size_t max_bytes) {
    if (len <= max_bytes) {
        return len;
    }
    size_t cut = max_bytes;
    while (cut > 0u && ((uint8_t)s[cut] & 0xC0u) == 0x80u) {
        cut--;
    }
    return cut;
}

static bool slice_eq_ci(const char *a, size_t alen, const char *b) {
    size_t blen = strlen(b);
    if (alen != blen) {
        return false;
    }
    for (size_t i = 0u; i < alen; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool local_name_eq_ci(const char *name, size_t len, const char *target) {
    const char *colon = (const char *)memchr(name, ':', len);
    if (colon != NULL) {
        size_t off = (size_t)(colon - name) + 1u;
        name += off;
        len  -= off;
    }
    return slice_eq_ci(name, len, target);
}

static bool token_list_has_ci(const char *list, const char *token) {
    if (list == NULL || token == NULL || *token == '\0') {
        return false;
    }
    size_t tlen = strlen(token);
    const char *p = list;
    while (*p != '\0') {
        while (*p != '\0' && isspace((unsigned char)*p)) {
            p++;
        }
        const char *start = p;
        while (*p != '\0' && !isspace((unsigned char)*p)) {
            p++;
        }
        size_t wlen = (size_t)(p - start);
        if (wlen == tlen && slice_eq_ci(start, wlen, token)) {
            return true;
        }
    }
    return false;
}

static bool str_icontains(const char *hay, const char *needle) {
    if (hay == NULL || needle == NULL) {
        return false;
    }
    size_t nlen = strlen(needle);
    if (nlen == 0u) {
        return true;
    }
    size_t hlen = strlen(hay);
    if (hlen < nlen) {
        return false;
    }
    for (size_t i = 0u; i + nlen <= hlen; i++) {
        if (slice_eq_ci(hay + i, nlen, needle)) {
            return true;
        }
    }
    return false;
}

/* -------------------------------------------------------------------------
 * HTML / XML Named & Numeric Entity Decoder
 * ------------------------------------------------------------------------- */
typedef struct {
    const char *name;
    uint32_t    cp;
} html_entity_t;

static const html_entity_t k_entities[] = {
    /* Core XML */
    { "amp",    0x0026u }, { "lt",     0x003Cu }, { "gt",     0x003Eu },
    { "quot",   0x0022u }, { "apos",   0x0027u },
    /* Spaces, hyphens, format */
    { "nbsp",   0x00A0u }, { "ensp",   0x2002u }, { "emsp",   0x2003u },
    { "thinsp", 0x2009u }, { "shy",    0x00ADu }, { "zwj",    0x200Du },
    { "zwnj",   0x200Cu }, { "lrm",    0x200Eu }, { "rlm",    0x200Fu },
    /* Quotes & Punctuation */
    { "ldquo",  0x201Cu }, { "rdquo",  0x201Du }, { "lsquo",  0x2018u },
    { "rsquo",  0x2019u }, { "sbquo",  0x201Au }, { "bdquo",  0x201Eu },
    { "laquo",  0x00ABu }, { "raquo",  0x00BBu }, { "lsaquo", 0x2039u },
    { "rsaquo", 0x203Au }, { "mdash",  0x2014u }, { "ndash",  0x2013u },
    { "hellip", 0x2026u }, { "middot", 0x00B7u }, { "bull",   0x2022u },
    { "prime",  0x2032u }, { "Prime",  0x2033u }, { "sect",   0x00A7u },
    { "para",   0x00B6u }, { "dagger", 0x2020u }, { "Dagger", 0x2021u },
    { "permil", 0x2030u }, { "horbar", 0x2015u }, { "tilde",  0x02DCu },
    /* Symbols, Math, Currency */
    { "copy",   0x00A9u }, { "reg",    0x00AEu }, { "trade",  0x2122u },
    { "deg",    0x00B0u }, { "plusmn", 0x00B1u }, { "times",  0x00D7u },
    { "divide", 0x00F7u }, { "minus",  0x2212u }, { "frac12", 0x00BDu },
    { "frac14", 0x00BCu }, { "frac34", 0x00BEu }, { "sup1",   0x00B9u },
    { "sup2",   0x00B2u }, { "sup3",   0x00B3u }, { "cent",   0x00A2u },
    { "pound",  0x00A3u }, { "yen",    0x00A5u }, { "euro",   0x20ACu },
    { "curren", 0x00A4u }, { "rarr",   0x2192u }, { "larr",   0x2190u },
    { "uarr",   0x2191u }, { "darr",   0x2193u }, { "harr",   0x2194u },
    { "hearts", 0x2665u }, { "diams",  0x2666u }, { "clubs",  0x2663u },
    { "spades", 0x2660u }, { "infin",  0x221Eu }, { "ne",     0x2260u },
    { "le",     0x2264u }, { "ge",     0x2265u }, { "asymp",  0x2248u },
    /* Common Latin-1 letters */
    { "Agrave", 0x00C0u }, { "Aacute", 0x00C1u }, { "Acirc",  0x00C2u },
    { "Atilde", 0x00C3u }, { "Auml",   0x00C4u }, { "Aring",  0x00C5u },
    { "AElig",  0x00C6u }, { "Ccedil", 0x00C7u }, { "Egrave", 0x00C8u },
    { "Eacute", 0x00C9u }, { "Ecirc",  0x00CAu }, { "Euml",   0x00CBu },
    { "Igrave", 0x00CCu }, { "Iacute", 0x00CDu }, { "Icirc",  0x00CEu },
    { "Iuml",   0x00CFu }, { "Ntilde", 0x00D1u }, { "Ograve", 0x00D2u },
    { "Oacute", 0x00D3u }, { "Ocirc",  0x00D4u }, { "Otilde", 0x00D5u },
    { "Ouml",   0x00D6u }, { "Oslash", 0x00D8u }, { "OElig",  0x0152u },
    { "Ugrave", 0x00D9u }, { "Uacute", 0x00DAu }, { "Ucirc",  0x00DBu },
    { "Uuml",   0x00DCu }, { "Yacute", 0x00DDu }, { "szlig",  0x00DFu },
    { "agrave", 0x00E0u }, { "aacute", 0x00E1u }, { "acirc",  0x00E2u },
    { "atilde", 0x00E3u }, { "auml",   0x00E4u }, { "aring",  0x00E5u },
    { "aelig",  0x00E6u }, { "ccedil", 0x00E7u }, { "egrave", 0x00E8u },
    { "eacute", 0x00E9u }, { "ecirc",  0x00EAu }, { "euml",   0x00EBu },
    { "igrave", 0x00ECu }, { "iacute", 0x00EDu }, { "icirc",  0x00EEu },
    { "iuml",   0x00EFu }, { "ntilde", 0x00F1u }, { "ograve", 0x00F2u },
    { "oacute", 0x00F3u }, { "ocirc",  0x00F4u }, { "otilde", 0x00F5u },
    { "ouml",   0x00F6u }, { "oslash", 0x00F8u }, { "oelig",  0x0153u },
    { "ugrave", 0x00F9u }, { "uacute", 0x00FAu }, { "ucirc",  0x00FBu },
    { "uuml",   0x00FCu }, { "yacute", 0x00FDu }, { "yuml",   0x00FFu }
};

static bool try_decode_entity_at(const char *s, size_t len, size_t *out_consumed, uint32_t *out_cp) {
    if (len < 3u || s[0] != '&') {
        return false;
    }
    size_t semi = 1u;
    while (semi < len && semi <= 16u && s[semi] != ';') {
        char c = s[semi];
        if (!isalnum((unsigned char)c) && c != '#') {
            return false;
        }
        semi++;
    }
    if (semi >= len || s[semi] != ';' || semi < 2u) {
        return false;
    }

    const char *body = s + 1u;
    size_t blen = semi - 1u;

    if (body[0] == '#') {
        if (blen < 2u) {
            return false;
        }
        uint64_t val = 0ull;
        if (body[1] == 'x' || body[1] == 'X') {
            if (blen < 3u) {
                return false;
            }
            for (size_t i = 2u; i < blen; i++) {
                char c = body[i];
                uint32_t d = 0u;
                if (c >= '0' && c <= '9')      d = (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f') d = 10u + (uint32_t)(c - 'a');
                else if (c >= 'A' && c <= 'F') d = 10u + (uint32_t)(c - 'A');
                else return false;
                val = (val << 4) | (uint64_t)d;
                if (val > 0x10FFFFull) {
                    val = 0xFFFDull;
                }
            }
        } else {
            for (size_t i = 1u; i < blen; i++) {
                char c = body[i];
                if (c < '0' || c > '9') {
                    return false;
                }
                val = val * 10ull + (uint64_t)(c - '0');
                if (val > 0x10FFFFull) {
                    val = 0xFFFDull;
                }
            }
        }
        if (val == 0ull || (val >= 0xD800ull && val <= 0xDFFFull) || val > 0x10FFFFull) {
            val = 0xFFFDull;
        }
        *out_cp       = (uint32_t)val;
        *out_consumed = semi + 1u;
        return true;
    }

    /* Named entity lookup (case-sensitive first, then case-insensitive fallback for AMP/NBSP/etc.) */
    for (size_t i = 0u; i < sizeof(k_entities) / sizeof(k_entities[0]); i++) {
        if (strlen(k_entities[i].name) == blen && memcmp(k_entities[i].name, body, blen) == 0) {
            *out_cp       = k_entities[i].cp;
            *out_consumed = semi + 1u;
            return true;
        }
    }
    for (size_t i = 0u; i < sizeof(k_entities) / sizeof(k_entities[0]); i++) {
        if (slice_eq_ci(body, blen, k_entities[i].name)) {
            *out_cp       = k_entities[i].cp;
            *out_consumed = semi + 1u;
            return true;
        }
    }
    return false;
}

static bool decode_entities_to_sb(const char *src, size_t len, str_buf_t *out) {
    size_t pos = 0u;
    while (pos < len) {
        if (src[pos] == '&') {
            size_t consumed = 0u;
            uint32_t cp = 0u;
            if (try_decode_entity_at(src + pos, len - pos, &consumed, &cp)) {
                if (!sb_append_utf8_cp(out, cp)) {
                    return false;
                }
                pos += consumed;
                continue;
            }
        }
        uint32_t cp = 0u;
        size_t adv = utf8_decode_forgiving((const uint8_t *)src + pos, len - pos, &cp);
        if (!sb_append_utf8_cp(out, cp)) {
            return false;
        }
        pos += adv;
    }
    return true;
}

/* Normalize metadata / TOC single-line text: collapse ASCII whitespace, strip C0/C1 & zero-width, trim */
static bool clean_single_line_utf8(const char *raw, size_t raw_len, bool decode_ent, str_buf_t *out) {
    sb_clear(out);
    str_buf_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    const char *src = raw;
    size_t slen = raw_len;
    if (decode_ent) {
        if (!decode_entities_to_sb(raw, raw_len, &tmp)) {
            sb_free(&tmp);
            return false;
        }
        src  = (tmp.data != NULL) ? tmp.data : "";
        slen = tmp.len;
    }

    bool prev_space = true; /* suppress leading spaces */
    size_t pos = 0u;
    while (pos < slen) {
        uint32_t cp = 0u;
        size_t adv = utf8_decode_forgiving((const uint8_t *)src + pos, slen - pos, &cp);
        pos += adv;

        if (cp == 0x20u || cp == 0x09u || cp == 0x0Au || cp == 0x0Du || cp == 0x0Cu || cp == 0x2028u || cp == 0x2029u) {
            if (!prev_space) {
                if (!sb_append_ch(out, ' ')) {
                    sb_free(&tmp);
                    return false;
                }
                prev_space = true;
            }
            continue;
        }
        if (cp < 0x20u || (cp >= 0x7Fu && cp <= 0x9Fu) || should_strip_non_display_cp(cp)) {
            continue;
        }
        if (!sb_append_utf8_cp(out, cp)) {
            sb_free(&tmp);
            return false;
        }
        prev_space = false;
    }

    while (out->len > 0u && out->data[out->len - 1u] == ' ') {
        out->len--;
        out->data[out->len] = '\0';
    }
    sb_free(&tmp);
    return true;
}

/* -------------------------------------------------------------------------
 * ZIP Path Resolution & Percent Decoding
 * ------------------------------------------------------------------------- */
static int hex_val(char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return 10 + (int)(c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (int)(c - 'A');
    return -1;
}

static bool percent_decode_to_sb(const char *s, size_t len, str_buf_t *out) {
    sb_clear(out);
    for (size_t i = 0u; i < len; i++) {
        if (s[i] == '%' && i + 2u < len) {
            int hi = hex_val(s[i + 1u]);
            int lo = hex_val(s[i + 2u]);
            if (hi >= 0 && lo >= 0) {
                char b = (char)((hi << 4) | lo);
                if (!sb_append_ch(out, b)) {
                    return false;
                }
                i += 2u;
                continue;
            }
        }
        if (!sb_append_ch(out, s[i])) {
            return false;
        }
    }
    return true;
}

static bool resolve_href_and_frag(const char *base_zip_path, const char *href,
                                  str_buf_t *out_zip_path, str_buf_t *out_frag) {
    sb_clear(out_zip_path);
    if (out_frag != NULL) {
        sb_clear(out_frag);
    }
    if (href == NULL) {
        return false;
    }

    /* Trim leading/trailing whitespace on href */
    while (*href != '\0' && isspace((unsigned char)*href)) {
        href++;
    }
    size_t hlen = strlen(href);
    while (hlen > 0u && isspace((unsigned char)href[hlen - 1u])) {
        hlen--;
    }

    /* Reject external schemes (http:, https:, mailto:, data:, javascript:) */
    for (size_t i = 0u; i < hlen; i++) {
        if (href[i] == ':' && i > 0u) {
            return false;
        }
        if (href[i] == '/' || href[i] == '#' || href[i] == '?') {
            break;
        }
    }

    const char *hash = (const char *)memchr(href, '#', hlen);
    size_t path_part_len = (hash != NULL) ? (size_t)(hash - href) : hlen;
    const char *qmark = (const char *)memchr(href, '?', path_part_len);
    if (qmark != NULL) {
        path_part_len = (size_t)(qmark - href);
    }

    if (hash != NULL && out_frag != NULL) {
        size_t flen = hlen - (size_t)(hash - href) - 1u;
        if (!percent_decode_to_sb(hash + 1, flen, out_frag)) {
            return false;
        }
    }

    /* Fragment-only href="#sec1" resolves to base_zip_path itself */
    if (path_part_len == 0u) {
        return sb_append_cstr(out_zip_path, (base_zip_path != NULL) ? base_zip_path : "");
    }

    str_buf_t dec_rel;
    memset(&dec_rel, 0, sizeof(dec_rel));
    if (!percent_decode_to_sb(href, path_part_len, &dec_rel)) {
        sb_free(&dec_rel);
        return false;
    }

    str_buf_t combined;
    memset(&combined, 0, sizeof(combined));
    if (dec_rel.len > 0u && dec_rel.data[0] == '/') {
        if (!sb_append(&combined, dec_rel.data + 1, dec_rel.len - 1u)) {
            sb_free(&dec_rel);
            sb_free(&combined);
            return false;
        }
    } else {
        if (base_zip_path != NULL && base_zip_path[0] != '\0') {
            const char *slash = strrchr(base_zip_path, '/');
            if (slash != NULL) {
                if (!sb_append(&combined, base_zip_path, (size_t)(slash - base_zip_path) + 1u)) {
                    sb_free(&dec_rel);
                    sb_free(&combined);
                    return false;
                }
            }
        }
        if (!sb_append(&combined, dec_rel.data, dec_rel.len)) {
            sb_free(&dec_rel);
            sb_free(&combined);
            return false;
        }
    }
    sb_free(&dec_rel);

    /* Normalize '.' and '..' path segments and convert '\\' to '/' */
    for (size_t i = 0u; i < combined.len; i++) {
        if (combined.data[i] == '\\') {
            combined.data[i] = '/';
        }
    }

    typedef struct { const char *p; size_t n; } seg_t;
    seg_t segs[128];
    size_t seg_cnt = 0u;

    size_t pos = 0u;
    while (pos < combined.len) {
        while (pos < combined.len && combined.data[pos] == '/') {
            pos++;
        }
        if (pos >= combined.len) {
            break;
        }
        size_t end = pos;
        while (end < combined.len && combined.data[end] != '/') {
            end++;
        }
        size_t slen = end - pos;
        const char *sp = combined.data + pos;
        if (slen == 1u && sp[0] == '.') {
            /* skip */
        } else if (slen == 2u && sp[0] == '.' && sp[1] == '.') {
            if (seg_cnt > 0u) {
                seg_cnt--;
            }
        } else if (seg_cnt < 128u) {
            segs[seg_cnt].p = sp;
            segs[seg_cnt].n = slen;
            seg_cnt++;
        }
        pos = end;
    }

    for (size_t i = 0u; i < seg_cnt; i++) {
        if (i > 0u && !sb_append_ch(out_zip_path, '/')) {
            sb_free(&combined);
            return false;
        }
        if (!sb_append(out_zip_path, segs[i].p, segs[i].n)) {
            sb_free(&combined);
            return false;
        }
    }
    sb_free(&combined);
    return out_zip_path->len > 0u;
}

static int epub_locate_entry(mz_zip_archive *zip, const char *zip_path) {
    if (zip_path == NULL || zip_path[0] == '\0') {
        return -1;
    }
    int idx = mz_zip_reader_locate_file(zip, zip_path, NULL, MZ_ZIP_FLAG_CASE_SENSITIVE);
    if (idx < 0) {
        idx = mz_zip_reader_locate_file(zip, zip_path, NULL, 0u);
    }
    if (idx < 0 || mz_zip_reader_is_file_a_directory(zip, (mz_uint)idx)) {
        return -1;
    }
    return idx;
}

static uint8_t *epub_extract_entry_by_idx(mz_zip_archive *zip, int file_idx, size_t *out_size) {
    if (file_idx < 0) {
        return NULL;
    }
    size_t sz = 0u;
    void *p = mz_zip_reader_extract_to_heap(zip, (mz_uint)file_idx, &sz, 0u);
    if (p == NULL) {
        return NULL;
    }
    *out_size = sz;
    return (uint8_t *)p;
}

static uint8_t *epub_extract_entry(mz_zip_archive *zip, const char *zip_path, size_t *out_size) {
    int idx = epub_locate_entry(zip, zip_path);
    return epub_extract_entry_by_idx(zip, idx, out_size);
}

/* -------------------------------------------------------------------------
 * Lightweight Zero-Recursion Pull XML / XHTML Tokenizer
 * ------------------------------------------------------------------------- */
typedef enum {
    XML_TOK_EOF       = 0,
    XML_TOK_TEXT      = 1,
    XML_TOK_TAG_OPEN  = 2,
    XML_TOK_TAG_CLOSE = 3
} xml_tok_kind_t;

typedef struct {
    xml_tok_kind_t kind;
    const char    *ptr;          /* TEXT content or tag name */
    size_t         len;
    const char    *attrs;        /* TAG_OPEN raw attribute slice */
    size_t         attrs_len;
    bool           self_closing;
    bool           is_cdata;
} xml_tok_t;

typedef struct {
    const char *src;
    size_t      len;
    size_t      pos;
} xml_lexer_t;

static void xml_lexer_init(xml_lexer_t *xl, const uint8_t *buf, size_t len) {
    size_t off = 0u;
    if (len >= 3u && buf[0] == 0xEFu && buf[1] == 0xBBu && buf[2] == 0xBFu) {
        off = 3u; /* Strip UTF-8 BOM */
    }
    xl->src = (const char *)(buf + off);
    xl->len = len - off;
    xl->pos = 0u;
}

static bool is_tag_name_start_char(char c) {
    unsigned char u = (unsigned char)c;
    return isalpha(u) || c == '_' || c == ':' || u >= 0x80u;
}

static bool is_tag_name_char(char c) {
    unsigned char u = (unsigned char)c;
    return isalnum(u) || c == '_' || c == ':' || c == '-' || c == '.' || u >= 0x80u;
}

/* Scan directly to closing </script> or </style> when inside raw-text HTML elements */
static void xml_skip_raw_element(xml_lexer_t *xl, const char *tag_name, size_t tag_len) {
    while (xl->pos < xl->len) {
        if (xl->src[xl->pos] == '<'
            && xl->pos + 2u + tag_len <= xl->len
            && xl->src[xl->pos + 1u] == '/') {
            const char *cand = xl->src + xl->pos + 2u;
            bool match = true;
            for (size_t i = 0u; i < tag_len; i++) {
                if (tolower((unsigned char)cand[i]) != tolower((unsigned char)tag_name[i])) {
                    match = false;
                    break;
                }
            }
            if (match) {
                size_t after = xl->pos + 2u + tag_len;
                if (after == xl->len || !is_tag_name_char(xl->src[after])) {
                    /* Advance past '>' of </script> or </style> */
                    xl->pos = after;
                    while (xl->pos < xl->len && xl->src[xl->pos] != '>') {
                        xl->pos++;
                    }
                    if (xl->pos < xl->len) {
                        xl->pos++;
                    }
                    return;
                }
            }
        }
        xl->pos++;
    }
}

static xml_tok_kind_t xml_next_tok(xml_lexer_t *xl, xml_tok_t *out) {
    memset(out, 0, sizeof(*out));

    while (xl->pos < xl->len) {
        if (xl->src[xl->pos] != '<') {
            size_t start = xl->pos;
            while (xl->pos < xl->len && xl->src[xl->pos] != '<') {
                xl->pos++;
            }
            out->kind     = XML_TOK_TEXT;
            out->ptr      = xl->src + start;
            out->len      = xl->pos - start;
            out->is_cdata = false;
            return XML_TOK_TEXT;
        }

        size_t rem = xl->len - xl->pos;

        /* 1. Comment <!-- ... --> */
        if (rem >= 4u && memcmp(xl->src + xl->pos, "<!--", 4u) == 0) {
            xl->pos += 4u;
            while (xl->pos + 3u <= xl->len && memcmp(xl->src + xl->pos, "-->", 3u) != 0) {
                xl->pos++;
            }
            xl->pos = (xl->pos + 3u <= xl->len) ? (xl->pos + 3u) : xl->len;
            continue;
        }

        /* 2. CDATA <![CDATA[ ... ]]> */
        if (rem >= 9u && memcmp(xl->src + xl->pos, "<![CDATA[", 9u) == 0) {
            xl->pos += 9u;
            size_t start = xl->pos;
            while (xl->pos + 3u <= xl->len && memcmp(xl->src + xl->pos, "]]>", 3u) != 0) {
                xl->pos++;
            }
            size_t clen = xl->pos - start;
            xl->pos = (xl->pos + 3u <= xl->len) ? (xl->pos + 3u) : xl->len;
            out->kind     = XML_TOK_TEXT;
            out->ptr      = xl->src + start;
            out->len      = clen;
            out->is_cdata = true;
            return XML_TOK_TEXT;
        }

        /* 3. Processing instruction <? ... ?> */
        if (rem >= 2u && xl->src[xl->pos + 1u] == '?') {
            xl->pos += 2u;
            while (xl->pos + 2u <= xl->len && memcmp(xl->src + xl->pos, "?>", 2u) != 0) {
                xl->pos++;
            }
            xl->pos = (xl->pos + 2u <= xl->len) ? (xl->pos + 2u) : xl->len;
            continue;
        }

        /* 4. Declaration <!DOCTYPE ... > / <!ENTITY ... > (handles internal [...] subset) */
        if (rem >= 2u && xl->src[xl->pos + 1u] == '!') {
            xl->pos += 2u;
            int bracket_depth = 0;
            char quote = 0;
            while (xl->pos < xl->len) {
                char c = xl->src[xl->pos++];
                if (quote != 0) {
                    if (c == quote) quote = 0;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                } else if (c == '[') {
                    bracket_depth++;
                } else if (c == ']' && bracket_depth > 0) {
                    bracket_depth--;
                } else if (c == '>' && bracket_depth == 0) {
                    break;
                }
            }
            continue;
        }

        /* 5. Closing tag </name ...> */
        if (rem >= 3u && xl->src[xl->pos + 1u] == '/' && is_tag_name_start_char(xl->src[xl->pos + 2u])) {
            xl->pos += 2u;
            size_t nstart = xl->pos;
            while (xl->pos < xl->len && is_tag_name_char(xl->src[xl->pos])) {
                xl->pos++;
            }
            size_t nlen = xl->pos - nstart;
            while (xl->pos < xl->len && xl->src[xl->pos] != '>') {
                xl->pos++;
            }
            if (xl->pos < xl->len) {
                xl->pos++;
            }
            out->kind = XML_TOK_TAG_CLOSE;
            out->ptr  = xl->src + nstart;
            out->len  = nlen;
            return XML_TOK_TAG_CLOSE;
        }

        /* 6. Opening tag <name attr="val"... /> */
        if (rem >= 2u && is_tag_name_start_char(xl->src[xl->pos + 1u])) {
            xl->pos += 1u;
            size_t nstart = xl->pos;
            while (xl->pos < xl->len && is_tag_name_char(xl->src[xl->pos])) {
                xl->pos++;
            }
            size_t nlen = xl->pos - nstart;
            size_t astart = xl->pos;

            char quote = 0;
            while (xl->pos < xl->len) {
                char c = xl->src[xl->pos];
                if (quote != 0) {
                    if (c == quote) {
                        quote = 0;
                    }
                    xl->pos++;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                    xl->pos++;
                } else if (c == '>') {
                    break;
                } else {
                    xl->pos++;
                }
            }

            size_t aend = xl->pos;
            bool self_close = false;
            if (aend > astart && xl->src[aend - 1u] == '/') {
                self_close = true;
                aend--;
            }
            if (xl->pos < xl->len && xl->src[xl->pos] == '>') {
                xl->pos++;
            }

            out->kind         = XML_TOK_TAG_OPEN;
            out->ptr          = xl->src + nstart;
            out->len          = nlen;
            out->attrs        = xl->src + astart;
            out->attrs_len    = aend - astart;
            out->self_closing = self_close;
            return XML_TOK_TAG_OPEN;
        }

        /* Stray unescaped '<' in malformed HTML: emit as literal '<' text */
        out->kind = XML_TOK_TEXT;
        out->ptr  = xl->src + xl->pos;
        out->len  = 1u;
        xl->pos++;
        return XML_TOK_TEXT;
    }

    out->kind = XML_TOK_EOF;
    return XML_TOK_EOF;
}

typedef struct {
    const char *p;
    const char *end;
} xml_attr_iter_t;

static void xml_attr_iter_init(xml_attr_iter_t *it, const xml_tok_t *tok) {
    it->p   = tok->attrs;
    it->end = tok->attrs + tok->attrs_len;
}

static bool xml_attr_next(xml_attr_iter_t *it,
                          const char **out_name, size_t *out_name_len,
                          str_buf_t *out_val) {
    sb_clear(out_val);
    while (it->p < it->end && (isspace((unsigned char)*it->p) || *it->p == '/')) {
        it->p++;
    }
    if (it->p >= it->end) {
        return false;
    }

    const char *nstart = it->p;
    while (it->p < it->end
           && !isspace((unsigned char)*it->p)
           && *it->p != '='
           && *it->p != '/'
           && *it->p != '>') {
        it->p++;
    }
    size_t nlen = (size_t)(it->p - nstart);
    if (nlen == 0u) {
        it->p++;
        return xml_attr_next(it, out_name, out_name_len, out_val);
    }

    *out_name     = nstart;
    *out_name_len = nlen;

    const char *save = it->p;
    while (it->p < it->end && isspace((unsigned char)*it->p)) {
        it->p++;
    }
    if (it->p >= it->end || *it->p != '=') {
        it->p = save;
        return true; /* Boolean attribute with empty value */
    }
    it->p++; /* skip '=' */
    while (it->p < it->end && isspace((unsigned char)*it->p)) {
        it->p++;
    }
    if (it->p >= it->end) {
        return true;
    }

    const char *vstart = NULL;
    size_t vlen = 0u;
    if (*it->p == '"' || *it->p == '\'') {
        char q = *it->p++;
        vstart = it->p;
        while (it->p < it->end && *it->p != q) {
            it->p++;
        }
        vlen = (size_t)(it->p - vstart);
        if (it->p < it->end && *it->p == q) {
            it->p++;
        }
    } else {
        vstart = it->p;
        while (it->p < it->end && !isspace((unsigned char)*it->p)) {
            it->p++;
        }
        vlen = (size_t)(it->p - vstart);
    }

    (void)decode_entities_to_sb(vstart, vlen, out_val);
    return true;
}

static bool xml_get_attr(const xml_tok_t *tok, const char *target_attr, bool match_local, str_buf_t *out_val) {
    xml_attr_iter_t it;
    xml_attr_iter_init(&it, tok);
    const char *aname = NULL;
    size_t alen = 0u;
    while (xml_attr_next(&it, &aname, &alen, out_val)) {
        bool ok = match_local ? local_name_eq_ci(aname, alen, target_attr)
                              : slice_eq_ci(aname, alen, target_attr);
        if (ok) {
            return true;
        }
    }
    sb_clear(out_val);
    return false;
}

/* -------------------------------------------------------------------------
 * OPF Package Data Structures & Parser (container.xml + content.opf)
 * ------------------------------------------------------------------------- */
typedef struct {
    char *id;
    char *zip_path;
    char *media_type;
    char *properties;
} opf_item_t;

typedef struct {
    char *idref;
    bool  linear_no;
} opf_spine_ref_t;

typedef struct {
    char            *opf_zip_path;
    char            *title;
    char           **authors;
    size_t           author_count;
    size_t           author_cap;
    char            *lang;
    char            *book_id;
    char            *publisher;
    char            *description;
    char            *cover_meta_id;
    char            *spine_toc_id;
    opf_item_t      *items;
    size_t           item_count;
    size_t           item_cap;
    opf_spine_ref_t *spine;
    size_t           spine_count;
    size_t           spine_cap;
} opf_package_t;

static void opf_package_free(opf_package_t *pkg) {
    free(pkg->opf_zip_path);
    free(pkg->title);
    for (size_t i = 0u; i < pkg->author_count; i++) {
        free(pkg->authors[i]);
    }
    free(pkg->authors);
    free(pkg->lang);
    free(pkg->book_id);
    free(pkg->publisher);
    free(pkg->description);
    free(pkg->cover_meta_id);
    free(pkg->spine_toc_id);
    for (size_t i = 0u; i < pkg->item_count; i++) {
        free(pkg->items[i].id);
        free(pkg->items[i].zip_path);
        free(pkg->items[i].media_type);
        free(pkg->items[i].properties);
    }
    free(pkg->items);
    for (size_t i = 0u; i < pkg->spine_count; i++) {
        free(pkg->spine[i].idref);
    }
    free(pkg->spine);
    memset(pkg, 0, sizeof(*pkg));
}

static const opf_item_t *opf_find_item_by_id(const opf_package_t *pkg, const char *id) {
    if (id == NULL || id[0] == '\0') {
        return NULL;
    }
    for (size_t i = 0u; i < pkg->item_count; i++) {
        if (pkg->items[i].id != NULL && strcmp(pkg->items[i].id, id) == 0) {
            return &pkg->items[i];
        }
    }
    return NULL;
}

static bool parse_container_xml(mz_zip_archive *zip, str_buf_t *out_opf_path) {
    size_t xml_len = 0u;
    uint8_t *xml = epub_extract_entry(zip, "META-INF/container.xml", &xml_len);
    if (xml == NULL) {
        return false;
    }

    bool found = false;
    xml_lexer_t xl;
    xml_lexer_init(&xl, xml, xml_len);
    xml_tok_t tok;
    str_buf_t val;
    memset(&val, 0, sizeof(val));

    while (xml_next_tok(&xl, &tok) != XML_TOK_EOF) {
        if (tok.kind == XML_TOK_TAG_OPEN && local_name_eq_ci(tok.ptr, tok.len, "rootfile")) {
            if (xml_get_attr(&tok, "full-path", false, &val) && val.len > 0u) {
                if (resolve_href_and_frag("", val.data, out_opf_path, NULL)) {
                    found = true;
                    break;
                }
            }
        }
    }

    sb_free(&val);
    free(xml);
    return found;
}

static bool parse_opf_package(mz_zip_archive *zip, const char *opf_zip_path, opf_package_t *pkg) {
    memset(pkg, 0, sizeof(*pkg));
    pkg->opf_zip_path = dup_cstr(opf_zip_path);
    if (pkg->opf_zip_path == NULL) {
        return false;
    }

    size_t xml_len = 0u;
    uint8_t *xml = epub_extract_entry(zip, opf_zip_path, &xml_len);
    if (xml == NULL) {
        return false;
    }

    xml_lexer_t xl;
    xml_lexer_init(&xl, xml, xml_len);
    xml_tok_t tok;

    bool in_metadata = false;
    bool in_manifest = false;
    bool in_spine    = false;

    enum {
        DC_NONE = 0,
        DC_TITLE,
        DC_CREATOR,
        DC_LANG,
        DC_ID,
        DC_PUB,
        DC_DESC
    } cur_dc = DC_NONE;

    str_buf_t dc_raw, clean_sb, attr_a, attr_b, attr_c, attr_d, resolved_sb;
    memset(&dc_raw, 0, sizeof(dc_raw));
    memset(&clean_sb, 0, sizeof(clean_sb));
    memset(&attr_a, 0, sizeof(attr_a));
    memset(&attr_b, 0, sizeof(attr_b));
    memset(&attr_c, 0, sizeof(attr_c));
    memset(&attr_d, 0, sizeof(attr_d));
    memset(&resolved_sb, 0, sizeof(resolved_sb));

    bool ok = true;

    while (ok && xml_next_tok(&xl, &tok) != XML_TOK_EOF) {
        if (tok.kind == XML_TOK_TAG_OPEN) {
            if (local_name_eq_ci(tok.ptr, tok.len, "metadata")) {
                in_metadata = !tok.self_closing;
            } else if (local_name_eq_ci(tok.ptr, tok.len, "manifest")) {
                in_manifest = !tok.self_closing;
            } else if (local_name_eq_ci(tok.ptr, tok.len, "spine")) {
                in_spine = !tok.self_closing;
                if (xml_get_attr(&tok, "toc", false, &attr_a) && attr_a.len > 0u && pkg->spine_toc_id == NULL) {
                    pkg->spine_toc_id = dup_cstr(attr_a.data);
                }
            } else if (in_metadata) {
                if (local_name_eq_ci(tok.ptr, tok.len, "meta")) {
                    /* EPUB 2: <meta name="cover" content="cover-img-id"/> */
                    if (xml_get_attr(&tok, "name", false, &attr_a)
                        && slice_eq_ci(attr_a.data, attr_a.len, "cover")
                        && xml_get_attr(&tok, "content", false, &attr_b)
                        && attr_b.len > 0u
                        && pkg->cover_meta_id == NULL) {
                        pkg->cover_meta_id = dup_cstr(attr_b.data);
                    }
                } else if (!tok.self_closing) {
                    if (local_name_eq_ci(tok.ptr, tok.len, "title"))           { cur_dc = DC_TITLE;   sb_clear(&dc_raw); }
                    else if (local_name_eq_ci(tok.ptr, tok.len, "creator"))    { cur_dc = DC_CREATOR; sb_clear(&dc_raw); }
                    else if (local_name_eq_ci(tok.ptr, tok.len, "language"))   { cur_dc = DC_LANG;    sb_clear(&dc_raw); }
                    else if (local_name_eq_ci(tok.ptr, tok.len, "identifier")) { cur_dc = DC_ID;      sb_clear(&dc_raw); }
                    else if (local_name_eq_ci(tok.ptr, tok.len, "publisher"))  { cur_dc = DC_PUB;     sb_clear(&dc_raw); }
                    else if (local_name_eq_ci(tok.ptr, tok.len, "description")){ cur_dc = DC_DESC;    sb_clear(&dc_raw); }
                }
            } else if (in_manifest && local_name_eq_ci(tok.ptr, tok.len, "item")) {
                bool has_id   = xml_get_attr(&tok, "id", false, &attr_a);
                bool has_href = xml_get_attr(&tok, "href", false, &attr_b);
                (void)xml_get_attr(&tok, "media-type", false, &attr_c);
                (void)xml_get_attr(&tok, "properties", false, &attr_d);
                if (has_id && has_href && resolve_href_and_frag(opf_zip_path, attr_b.data, &resolved_sb, NULL)) {
                    if (pkg->item_count == pkg->item_cap) {
                        size_t ncap = (pkg->item_cap == 0u) ? 32u : pkg->item_cap * 2u;
                        opf_item_t *ni = (opf_item_t *)realloc(pkg->items, ncap * sizeof(opf_item_t));
                        if (ni == NULL) { ok = false; break; }
                        pkg->items    = ni;
                        pkg->item_cap = ncap;
                    }
                    opf_item_t *it = &pkg->items[pkg->item_count++];
                    it->id         = dup_cstr(attr_a.data);
                    it->zip_path   = dup_cstr(resolved_sb.data);
                    it->media_type = dup_cstr(attr_c.len > 0u ? attr_c.data : "");
                    it->properties = dup_cstr(attr_d.len > 0u ? attr_d.data : "");
                    if (it->id == NULL || it->zip_path == NULL || it->media_type == NULL || it->properties == NULL) {
                        ok = false;
                        break;
                    }
                }
            } else if (in_spine && local_name_eq_ci(tok.ptr, tok.len, "itemref")) {
                if (xml_get_attr(&tok, "idref", false, &attr_a) && attr_a.len > 0u) {
                    bool lin_no = xml_get_attr(&tok, "linear", false, &attr_b)
                               && slice_eq_ci(attr_b.data, attr_b.len, "no");
                    if (pkg->spine_count == pkg->spine_cap) {
                        size_t ncap = (pkg->spine_cap == 0u) ? 32u : pkg->spine_cap * 2u;
                        opf_spine_ref_t *ns = (opf_spine_ref_t *)realloc(pkg->spine, ncap * sizeof(opf_spine_ref_t));
                        if (ns == NULL) { ok = false; break; }
                        pkg->spine     = ns;
                        pkg->spine_cap = ncap;
                    }
                    pkg->spine[pkg->spine_count].idref     = dup_cstr(attr_a.data);
                    pkg->spine[pkg->spine_count].linear_no = lin_no;
                    if (pkg->spine[pkg->spine_count].idref == NULL) {
                        ok = false;
                        break;
                    }
                    pkg->spine_count++;
                }
            }
        } else if (tok.kind == XML_TOK_TEXT) {
            if (in_metadata && cur_dc != DC_NONE) {
                if (tok.is_cdata) {
                    if (!sb_append(&dc_raw, tok.ptr, tok.len)) { ok = false; break; }
                } else {
                    if (!decode_entities_to_sb(tok.ptr, tok.len, &dc_raw)) { ok = false; break; }
                }
            }
        } else if (tok.kind == XML_TOK_TAG_CLOSE) {
            if (local_name_eq_ci(tok.ptr, tok.len, "metadata")) {
                in_metadata = false;
                cur_dc      = DC_NONE;
            } else if (local_name_eq_ci(tok.ptr, tok.len, "manifest")) {
                in_manifest = false;
            } else if (local_name_eq_ci(tok.ptr, tok.len, "spine")) {
                in_spine = false;
            } else if (in_metadata && cur_dc != DC_NONE) {
                bool match = (cur_dc == DC_TITLE   && local_name_eq_ci(tok.ptr, tok.len, "title"))
                          || (cur_dc == DC_CREATOR && local_name_eq_ci(tok.ptr, tok.len, "creator"))
                          || (cur_dc == DC_LANG    && local_name_eq_ci(tok.ptr, tok.len, "language"))
                          || (cur_dc == DC_ID      && local_name_eq_ci(tok.ptr, tok.len, "identifier"))
                          || (cur_dc == DC_PUB     && local_name_eq_ci(tok.ptr, tok.len, "publisher"))
                          || (cur_dc == DC_DESC    && local_name_eq_ci(tok.ptr, tok.len, "description"));
                if (match) {
                    if (clean_single_line_utf8(dc_raw.data != NULL ? dc_raw.data : "", dc_raw.len, false, &clean_sb)
                        && clean_sb.len > 0u) {
                        if (cur_dc == DC_TITLE && pkg->title == NULL) {
                            pkg->title = dup_cstr(clean_sb.data);
                        } else if (cur_dc == DC_CREATOR) {
                            if (pkg->author_count == pkg->author_cap) {
                                size_t ncap = (pkg->author_cap == 0u) ? 4u : pkg->author_cap * 2u;
                                char **na = (char **)realloc(pkg->authors, ncap * sizeof(char *));
                                if (na == NULL) { ok = false; break; }
                                pkg->authors    = na;
                                pkg->author_cap = ncap;
                            }
                            pkg->authors[pkg->author_count++] = dup_cstr(clean_sb.data);
                        } else if (cur_dc == DC_LANG && pkg->lang == NULL) {
                            pkg->lang = dup_cstr(clean_sb.data);
                        } else if (cur_dc == DC_ID && pkg->book_id == NULL) {
                            pkg->book_id = dup_cstr(clean_sb.data);
                        } else if (cur_dc == DC_PUB && pkg->publisher == NULL) {
                            pkg->publisher = dup_cstr(clean_sb.data);
                        } else if (cur_dc == DC_DESC && pkg->description == NULL) {
                            pkg->description = dup_cstr(clean_sb.data);
                        }
                    }
                    cur_dc = DC_NONE;
                }
            }
        }
    }

    sb_free(&dc_raw);
    sb_free(&clean_sb);
    sb_free(&attr_a);
    sb_free(&attr_b);
    sb_free(&attr_c);
    sb_free(&attr_d);
    sb_free(&resolved_sb);
    free(xml);
    return ok && pkg->spine_count > 0u;
}

/* -------------------------------------------------------------------------
 * Image Probing, Decoding, Downscaling, Dithering, and Multi-Codec Selection
 * ------------------------------------------------------------------------- */
typedef struct {
    bool            no_images;
    bool            passthrough;
    ikb_pixel_fmt_t target_fmt;
    ikb_dither_t    dither;
    uint32_t        max_width;
} img_encode_opts_t;

typedef struct {
    char    *zip_path;
    bool     is_inline;
    uint16_t orig_w;
    uint16_t orig_h;
    uint16_t enc_w;
    uint16_t enc_h;
    uint16_t stride;
    uint8_t  pixel_fmt;
    uint8_t  codec;
    uint16_t flags;
    uint32_t raw_size;
    uint8_t *blob;
    uint32_t blob_size;
} encoded_image_t;

typedef struct {
    encoded_image_t *items;
    size_t           count;
    size_t           cap;
} img_cache_t;

static void img_cache_free(img_cache_t *c) {
    for (size_t i = 0u; i < c->count; i++) {
        free(c->items[i].zip_path);
        free(c->items[i].blob);
    }
    free(c->items);
    memset(c, 0, sizeof(*c));
}

static bool probe_png_size(const uint8_t *data, size_t len, uint16_t *out_w, uint16_t *out_h) {
    static const uint8_t k_sig[8] = { 0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    if (len < 24u || memcmp(data, k_sig, 8u) != 0 || memcmp(data + 12u, "IHDR", 4u) != 0) {
        return false;
    }
    uint32_t w = ((uint32_t)data[16] << 24) | ((uint32_t)data[17] << 16)
               | ((uint32_t)data[18] << 8)  | (uint32_t)data[19];
    uint32_t h = ((uint32_t)data[20] << 24) | ((uint32_t)data[21] << 16)
               | ((uint32_t)data[22] << 8)  | (uint32_t)data[23];
    if (w == 0u || h == 0u || w > 65535u || h > 65535u) {
        return false;
    }
    *out_w = (uint16_t)w;
    *out_h = (uint16_t)h;
    return true;
}

static bool probe_jpeg_size(const uint8_t *data, size_t len, uint16_t *out_w, uint16_t *out_h) {
    if (len < 4u || data[0] != 0xFFu || data[1] != 0xD8u) {
        return false;
    }
    size_t pos = 2u;
    while (pos + 1u < len) {
        if (data[pos] != 0xFFu) {
            pos++;
            continue;
        }
        while (pos < len && data[pos] == 0xFFu) {
            pos++;
        }
        if (pos >= len) {
            break;
        }
        uint8_t marker = data[pos++];
        if (marker == 0xD9u || marker == 0xDAu) {
            break;
        }
        if (marker == 0x01u || (marker >= 0xD0u && marker <= 0xD7u)) {
            continue;
        }
        if (pos + 2u > len) {
            return false;
        }
        uint16_t seg_len = (uint16_t)(((uint16_t)data[pos] << 8) | (uint16_t)data[pos + 1u]);
        if (seg_len < 2u || pos + (size_t)seg_len > len) {
            return false;
        }
        bool is_sof = (marker >= 0xC0u && marker <= 0xCFu
                       && marker != 0xC4u && marker != 0xC8u && marker != 0xCCu);
        if (is_sof) {
            if (seg_len < 7u) {
                return false;
            }
            uint16_t h = (uint16_t)(((uint16_t)data[pos + 3u] << 8) | (uint16_t)data[pos + 4u]);
            uint16_t w = (uint16_t)(((uint16_t)data[pos + 5u] << 8) | (uint16_t)data[pos + 6u]);
            if (w == 0u || h == 0u) {
                return false;
            }
            *out_w = w;
            *out_h = h;
            return true;
        }
        pos += (size_t)seg_len;
    }
    return false;
}

static bool parse_svg_positive_dim(const char *s, uint16_t *out_px) {
    if (s == NULL) return false;
    while (*s != '\0' && isspace((unsigned char)*s)) s++;
    if (*s == '\0' || *s == '-' || *s == '+') return false;
    char *endp = NULL;
    double val = strtod(s, &endp);
    if (endp == s || !(val > 0.0)) return false;
    while (*endp != '\0' && isspace((unsigned char)*endp)) endp++;
    if (*endp == '%') return false; /* relative percentage has no intrinsic pixel size */
    if (slice_eq_ci(endp, strlen(endp), "pt")) val = (val * 4.0) / 3.0;
    else if (slice_eq_ci(endp, strlen(endp), "in")) val *= 96.0;
    else if (slice_eq_ci(endp, strlen(endp), "cm")) val *= 37.79527559;
    else if (slice_eq_ci(endp, strlen(endp), "mm")) val *= 3.779527559;
    if (val < 1.0) val = 1.0;
    if (val > 65535.0) val = 65535.0;
    *out_px = (uint16_t)(val + 0.5);
    return *out_px > 0u;
}

static bool probe_svg_size(const uint8_t *data, size_t len, uint16_t *out_w, uint16_t *out_h) {
    if (data == NULL || len < 5u) return false;
    size_t scan_lim = (len > 4096u) ? 4096u : len;
    bool saw_svg = false;
    for (size_t i = 0u; i + 4u <= scan_lim; i++) {
        if (slice_eq_ci((const char *)(data + i), 4u, "<svg")) {
            saw_svg = true;
            break;
        }
    }
    if (!saw_svg) return false;

    xml_lexer_t xl;
    xml_lexer_init(&xl, data, scan_lim);
    xml_tok_t tok;
    str_buf_t sw, sh, vb;
    memset(&sw, 0, sizeof(sw));
    memset(&sh, 0, sizeof(sh));
    memset(&vb, 0, sizeof(vb));

    bool ok = false;
    while (xml_next_tok(&xl, &tok) != XML_TOK_EOF) {
        if (tok.kind == XML_TOK_TAG_OPEN && local_name_eq_ci(tok.ptr, tok.len, "svg")) {
            uint16_t pw = 0u, ph = 0u;
            bool has_vb = xml_get_attr(&tok, "viewBox", false, &vb);
            if (has_vb && vb.len > 0u) {
                /* Prefer clean viewBox user units first if positive integers/floats */
                const char *p = vb.data;
                double nums[4] = { 0.0, 0.0, 0.0, 0.0 };
                int cnt = 0;
                while (*p != '\0' && cnt < 4) {
                    while (*p != '\0' && (isspace((unsigned char)*p) || *p == ',')) p++;
                    if (*p == '\0') break;
                    char *endp = NULL;
                    nums[cnt] = strtod(p, &endp);
                    if (endp == p) break;
                    cnt++;
                    p = endp;
                }
                if (cnt == 4 && nums[2] > 0.0 && nums[3] > 0.0) {
                    double vw = nums[2] > 65535.0 ? 65535.0 : nums[2];
                    double vh = nums[3] > 65535.0 ? 65535.0 : nums[3];
                    pw = (uint16_t)(vw + 0.5);
                    ph = (uint16_t)(vh + 0.5);
                }
            }
            if (pw == 0u || ph == 0u) {
                bool hw = xml_get_attr(&tok, "width", false, &sw) && parse_svg_positive_dim(sw.data, &pw);
                bool hh = xml_get_attr(&tok, "height", false, &sh) && parse_svg_positive_dim(sh.data, &ph);
                if (!hw || !hh) {
                    pw = 0u;
                    ph = 0u;
                }
            }
            if (pw > 0u && ph > 0u) {
                *out_w = pw;
                *out_h = ph;
                ok = true;
            }
            break;
        }
    }
    sb_free(&sw);
    sb_free(&sh);
    sb_free(&vb);
    return ok;
}

static bool probe_image_buf_dims(const uint8_t *raw, size_t raw_len, uint16_t *out_w, uint16_t *out_h) {
    if (probe_png_size(raw, raw_len, out_w, out_h)
        || probe_jpeg_size(raw, raw_len, out_w, out_h)
        || probe_svg_size(raw, raw_len, out_w, out_h)) {
        return true;
    }
    if (raw_len <= (size_t)INT32_MAX) {
        int ix = 0, iy = 0, ic = 0;
        if (stbi_info_from_memory(raw, (int)raw_len, &ix, &iy, &ic) != 0 && ix > 0 && iy > 0) {
            *out_w = (uint16_t)(ix > 65535 ? 65535 : ix);
            *out_h = (uint16_t)(iy > 65535 ? 65535 : iy);
            return true;
        }
    }
    return false;
}

static bool probe_zip_image_dims(mz_zip_archive *zip, const char *zip_path, uint16_t *out_w, uint16_t *out_h) {
    size_t raw_len = 0u;
    uint8_t *raw = epub_extract_entry(zip, zip_path, &raw_len);
    if (raw == NULL || raw_len == 0u) {
        free(raw);
        return false;
    }
    bool ok = probe_image_buf_dims(raw, raw_len, out_w, out_h);
    free(raw);
    return ok;
}

static bool encode_single_image(mz_zip_archive *zip, const char *zip_path,
                                bool is_inline, bool is_cover,
                                const img_encode_opts_t *opts,
                                encoded_image_t *out) {
    memset(out, 0, sizeof(*out));
    out->zip_path  = dup_cstr(zip_path);
    out->is_inline = is_inline;
    if (out->zip_path == NULL) {
        return false;
    }

    uint16_t base_flags = (is_inline && !is_cover) ? (uint16_t)IKB_IMG_FLAG_IS_INLINE : 0u;

    size_t raw_len = 0u;
    uint8_t *raw = epub_extract_entry(zip, zip_path, &raw_len);
    if (raw == NULL || raw_len == 0u || raw_len > (size_t)INT32_MAX) {
        free(raw);
        if (is_cover) {
            free(out->zip_path);
            memset(out, 0, sizeof(*out));
            return false;
        }
        out->pixel_fmt = IKB_PIX_NONE;
        out->codec     = IKB_CODEC_RAW;
        out->flags     = (uint16_t)(base_flags | IKB_IMG_FLAG_SOURCE_MISSING);
        return true;
    }

    /* 1. --no-images mode (chapters only; cover omitted by caller) */
    if (opts->no_images) {
        uint16_t pw = 0u, ph = 0u;
        bool probed = probe_image_buf_dims(raw, raw_len, &pw, &ph);
        free(raw);
        out->orig_w    = probed ? pw : 0u;
        out->orig_h    = probed ? ph : 0u;
        out->pixel_fmt = IKB_PIX_NONE;
        out->codec     = IKB_CODEC_RAW;
        out->flags     = probed ? base_flags : (uint16_t)(base_flags | IKB_IMG_FLAG_SOURCE_MISSING);
        return true;
    }

    /* 2. --image-fmt passthrough (raw JPEG/PNG bytes + IKB_CODEC_RAW) */
    if (opts->passthrough) {
        uint16_t pw = 0u, ph = 0u;
        if (probe_png_size(raw, raw_len, &pw, &ph)) {
            out->orig_w    = pw;
            out->orig_h    = ph;
            out->enc_w     = pw;
            out->enc_h     = ph;
            out->stride    = 0u;
            out->pixel_fmt = IKB_PIX_PNG;
            out->codec     = IKB_CODEC_RAW;
            out->flags     = base_flags;
            out->raw_size  = (uint32_t)raw_len;
            out->blob      = raw;
            out->blob_size = (uint32_t)raw_len;
            return true;
        }
        if (probe_jpeg_size(raw, raw_len, &pw, &ph)) {
            out->orig_w    = pw;
            out->orig_h    = ph;
            out->enc_w     = pw;
            out->enc_h     = ph;
            out->stride    = 0u;
            out->pixel_fmt = IKB_PIX_JPEG;
            out->codec     = IKB_CODEC_RAW;
            out->flags     = base_flags;
            out->raw_size  = (uint32_t)raw_len;
            out->blob      = raw;
            out->blob_size = (uint32_t)raw_len;
            return true;
        }
        /* Non-JPEG/PNG (e.g. GIF/BMP) falls through to native grayscale decode */
    }

    /* 3. Native grayscale decode via stb_image -> composite alpha on white -> BT.601 L8 */
    int iw = 0, ih = 0, icomp = 0;
    stbi_uc *rgba = stbi_load_from_memory(raw, (int)raw_len, &iw, &ih, &icomp, 4);
    if (rgba == NULL || iw <= 0 || ih <= 0 || iw > 65535 || ih > 65535) {
        uint16_t fallback_w = 0u, fallback_h = 0u;
        (void)probe_svg_size(raw, raw_len, &fallback_w, &fallback_h);
        free(raw);
        if (rgba != NULL) {
            stbi_image_free(rgba);
        }
        if (is_cover) {
            free(out->zip_path);
            memset(out, 0, sizeof(*out));
            return false;
        }
        out->orig_w    = fallback_w;
        out->orig_h    = fallback_h;
        out->pixel_fmt = IKB_PIX_NONE;
        out->codec     = IKB_CODEC_RAW;
        out->flags     = (uint16_t)(base_flags | IKB_IMG_FLAG_SOURCE_MISSING);
        return true;
    }
    free(raw);

    bool has_alpha = (icomp == 2 || icomp == 4);
    uint16_t src_w = (uint16_t)iw;
    uint16_t src_h = (uint16_t)ih;
    size_t npix = (size_t)src_w * (size_t)src_h;

    uint8_t *l8_src = (uint8_t *)malloc(npix);
    if (l8_src == NULL) {
        stbi_image_free(rgba);
        free(out->zip_path);
        memset(out, 0, sizeof(*out));
        return false;
    }

    for (size_t p = 0u; p < npix; p++) {
        uint32_t r = (uint32_t)rgba[p * 4u + 0u];
        uint32_t g = (uint32_t)rgba[p * 4u + 1u];
        uint32_t b = (uint32_t)rgba[p * 4u + 2u];
        uint32_t a = (uint32_t)rgba[p * 4u + 3u];
        if (a < 255u) {
            uint32_t inv = 255u - a;
            r = (r * a + 255u * inv + 127u) / 255u;
            g = (g * a + 255u * inv + 127u) / 255u;
            b = (b * a + 255u * inv + 127u) / 255u;
        }
        l8_src[p] = (uint8_t)((77u * r + 150u * g + 29u * b + 128u) >> 8);
    }
    stbi_image_free(rgba);

    /* 4. Deterministic integer downscaling (never upscaling small images) */
    uint32_t max_w = (opts->max_width > 0u && opts->max_width <= 65535u) ? opts->max_width : 65535u;
    uint32_t max_h = 65535u;
    if (is_inline && !is_cover) {
        if (max_w > EPUB2IKB_INLINE_MAX_W) {
            max_w = EPUB2IKB_INLINE_MAX_W;
        }
        max_h = EPUB2IKB_INLINE_MAX_H;
    }

    uint32_t dw = (uint32_t)src_w;
    uint32_t dh = (uint32_t)src_h;
    if (dw > max_w || dh > max_h) {
        if ((uint64_t)dw * (uint64_t)max_h >= (uint64_t)dh * (uint64_t)max_w) {
            dw = max_w;
            dh = (uint32_t)(((uint64_t)src_h * (uint64_t)max_w + (uint64_t)src_w / 2ull) / (uint64_t)src_w);
            if (dh == 0u) dh = 1u;
        } else {
            dh = max_h;
            dw = (uint32_t)(((uint64_t)src_w * (uint64_t)max_h + (uint64_t)src_h / 2ull) / (uint64_t)src_h);
            if (dw == 0u) dw = 1u;
        }
    }

    uint16_t enc_w = (uint16_t)dw;
    uint16_t enc_h = (uint16_t)dh;
    uint8_t *l8_cur = l8_src;

    if (enc_w != src_w || enc_h != src_h) {
        uint8_t *l8_scaled = (uint8_t *)malloc((size_t)enc_w * (size_t)enc_h);
        if (l8_scaled == NULL) {
            free(l8_src);
            free(out->zip_path);
            memset(out, 0, sizeof(*out));
            return false;
        }
        ikb_err_t sc_err;
        if ((uint32_t)src_w > 2u * (uint32_t)enc_w || (uint32_t)src_h > 2u * (uint32_t)enc_h) {
            sc_err = ikb_pixel_scale_box_l8(l8_src, src_w, src_h, src_w, l8_scaled, enc_w, enc_h, enc_w);
        } else {
            sc_err = ikb_pixel_scale_bilinear_l8(l8_src, src_w, src_h, src_w, l8_scaled, enc_w, enc_h, enc_w);
        }
        free(l8_src);
        if (sc_err != IKB_OK) {
            free(l8_scaled);
            free(out->zip_path);
            memset(out, 0, sizeof(*out));
            return false;
        }
        l8_cur = l8_scaled;
    }

    /* 5. Convert L8 -> target_fmt (I4/I2/I1/L8) with optional dithering */
    ikb_pixel_fmt_t dst_fmt = ikb_pixel_fmt_is_native(opts->target_fmt) ? opts->target_fmt : IKB_PIX_I4;
    uint16_t stride = 0u;
    if (ikb_pixel_calc_stride(dst_fmt, enc_w, &stride) != IKB_OK) {
        free(l8_cur);
        free(out->zip_path);
        memset(out, 0, sizeof(*out));
        return false;
    }
    size_t pix_raw_size = (size_t)stride * (size_t)enc_h;
    uint8_t *pix_buf = (uint8_t *)malloc(pix_raw_size);
    if (pix_buf == NULL) {
        free(l8_cur);
        free(out->zip_path);
        memset(out, 0, sizeof(*out));
        return false;
    }

    if (ikb_pixel_convert(l8_cur, enc_w, IKB_PIX_L8,
                          pix_buf, stride, dst_fmt,
                          enc_w, enc_h, opts->dither,
                          ikb_stdio_alloc_ptr()) != IKB_OK) {
        free(pix_buf);
        free(l8_cur);
        free(out->zip_path);
        memset(out, 0, sizeof(*out));
        return false;
    }
    free(l8_cur);

    /* 6. Compare RAW, PACKBITS, and LZ4_RAW -> pick strictly smallest! */
    uint8_t *best_buf   = pix_buf;
    size_t   best_size  = pix_raw_size;
    uint8_t  best_codec = IKB_CODEC_RAW;

    size_t pb_cap = ikb_packbits_compress_bound(stride, enc_h);
    if (pb_cap > 0u) {
        uint8_t *pb_buf = (uint8_t *)malloc(pb_cap);
        size_t pb_len = 0u;
        if (pb_buf != NULL
            && ikb_packbits_encode(pix_buf, stride, enc_h, pb_buf, pb_cap, &pb_len) == IKB_OK
            && pb_len > 0u && pb_len < best_size) {
            best_buf   = pb_buf;
            best_size  = pb_len;
            best_codec = IKB_CODEC_PACKBITS;
        } else {
            free(pb_buf);
        }
    }

    if (pix_raw_size >= 13u) {
        uint8_t *lz4_buf = (uint8_t *)malloc(pix_raw_size);
        size_t lz4_len = 0u;
        if (lz4_buf != NULL
            && ikb_lz4_encode(pix_buf, pix_raw_size, lz4_buf, pix_raw_size - 1u,
                              ikb_stdio_alloc_ptr(), &lz4_len) == IKB_OK
            && lz4_len > 0u && lz4_len < best_size) {
            if (best_buf != pix_buf) {
                free(best_buf);
            }
            best_buf   = lz4_buf;
            best_size  = lz4_len;
            best_codec = IKB_CODEC_LZ4_RAW;
        } else {
            free(lz4_buf);
        }
    }

    if (best_buf != pix_buf) {
        free(pix_buf);
    }

    uint16_t flags = base_flags;
    if (has_alpha) {
        flags |= IKB_IMG_FLAG_TRANSPARENT_WHITE;
    }
    if (opts->dither != IKB_DITHER_NONE && ikb_pixel_bpp(dst_fmt) < 8u) {
        flags |= IKB_IMG_FLAG_DITHERED;
    }

    out->orig_w    = src_w;
    out->orig_h    = src_h;
    out->enc_w     = enc_w;
    out->enc_h     = enc_h;
    out->stride    = stride;
    out->pixel_fmt = (uint8_t)dst_fmt;
    out->codec     = best_codec;
    out->flags     = flags;
    out->raw_size  = (uint32_t)pix_raw_size;
    out->blob      = best_buf;
    out->blob_size = (uint32_t)best_size;
    return true;
}

static const encoded_image_t *img_cache_get_or_encode(img_cache_t *cache, mz_zip_archive *zip,
                                                      const char *zip_path, bool is_inline,
                                                      const img_encode_opts_t *opts) {
    for (size_t i = 0u; i < cache->count; i++) {
        if (cache->items[i].is_inline == is_inline
            && strcmp(cache->items[i].zip_path, zip_path) == 0) {
            return &cache->items[i];
        }
    }
    if (cache->count == cache->cap) {
        size_t ncap = (cache->cap == 0u) ? 16u : cache->cap * 2u;
        encoded_image_t *ni = (encoded_image_t *)realloc(cache->items, ncap * sizeof(encoded_image_t));
        if (ni == NULL) {
            return NULL;
        }
        cache->items = ni;
        cache->cap   = ncap;
    }
    if (!encode_single_image(zip, zip_path, is_inline, false, opts, &cache->items[cache->count])) {
        return NULL;
    }
    cache->count++;
    return &cache->items[cache->count - 1u];
}

/* -------------------------------------------------------------------------
 * EPUB Footnote Pre-Scanner (<a epub:type="noteref"> + <aside>/target defs)
 * ------------------------------------------------------------------------- */
typedef struct {
    char *zip_path;
    char *frag_id;
    char *text;     /* cleaned single-line / U+2028 UTF-8 without '\n' */
    bool  suppress_body;
} fn_def_t;

typedef struct {
    fn_def_t *items;
    size_t    count;
    size_t    cap;
} fn_dict_t;

static void fn_dict_free(fn_dict_t *d) {
    for (size_t i = 0u; i < d->count; i++) {
        free(d->items[i].zip_path);
        free(d->items[i].frag_id);
        free(d->items[i].text);
    }
    free(d->items);
    memset(d, 0, sizeof(*d));
}

static fn_def_t *fn_dict_find(const fn_dict_t *d, const char *zip_path, const char *frag_id) {
    if (zip_path == NULL || frag_id == NULL || frag_id[0] == '\0') {
        return NULL;
    }
    for (size_t i = 0u; i < d->count; i++) {
        if (strcmp(d->items[i].zip_path, zip_path) == 0
            && strcmp(d->items[i].frag_id, frag_id) == 0) {
            return &d->items[i];
        }
    }
    return NULL;
}

static fn_def_t *fn_dict_upsert_target(fn_dict_t *d, const char *zip_path, const char *frag_id, bool suppress) {
    fn_def_t *existing = fn_dict_find(d, zip_path, frag_id);
    if (existing != NULL) {
        if (suppress) {
            existing->suppress_body = true;
        }
        return existing;
    }
    if (d->count == d->cap) {
        size_t ncap = (d->cap == 0u) ? 16u : d->cap * 2u;
        fn_def_t *ni = (fn_def_t *)realloc(d->items, ncap * sizeof(fn_def_t));
        if (ni == NULL) {
            return NULL;
        }
        d->items = ni;
        d->cap   = ncap;
    }
    fn_def_t *e = &d->items[d->count];
    memset(e, 0, sizeof(*e));
    e->zip_path      = dup_cstr(zip_path);
    e->frag_id       = dup_cstr(frag_id);
    e->suppress_body = suppress;
    if (e->zip_path == NULL || e->frag_id == NULL) {
        free(e->zip_path);
        free(e->frag_id);
        return NULL;
    }
    d->count++;
    return e;
}

/* Clean arbitrary footnote string (e.g. from alt="...") to valid §4.3(2) UTF-8:
 * U+2028 allowed, '\n' and C0/DEL/C1 forbidden, <= 65535 B */
static bool clean_footnote_utf8(const char *raw, size_t raw_len, str_buf_t *out) {
    sb_clear(out);
    bool prev_space = true;
    bool prev_break = true;

    size_t pos = 0u;
    while (pos < raw_len) {
        uint32_t cp = 0u;
        size_t adv = utf8_decode_forgiving((const uint8_t *)raw + pos, raw_len - pos, &cp);
        pos += adv;

        if (cp == 0x0Du) {
            if (pos < raw_len && raw[pos] == '\n') {
                pos++;
            }
            cp = 0x2028u;
        } else if (cp == 0x0Au || cp == 0x2029u) {
            cp = 0x2028u;
        }

        if (cp == 0x2028u) {
            while (out->len > 0u && out->data[out->len - 1u] == ' ') {
                out->len--;
                out->data[out->len] = '\0';
            }
            if (!prev_break && out->len > 0u) {
                if (!sb_append_utf8_cp(out, 0x2028u)) {
                    return false;
                }
                prev_break = true;
                prev_space = true;
            }
            continue;
        }

        if (cp == 0x20u || cp == 0x09u || cp == 0x0Cu) {
            if (!prev_space) {
                if (!sb_append_ch(out, ' ')) {
                    return false;
                }
                prev_space = true;
            }
            continue;
        }

        if (cp < 0x20u || (cp >= 0x7Fu && cp <= 0x9Fu) || should_strip_non_display_cp(cp)) {
            continue;
        }

        if (!sb_append_utf8_cp(out, cp)) {
            return false;
        }
        prev_space = false;
        prev_break = false;
    }

    /* Trim trailing spaces and trailing U+2028 (E2 80 A8) */
    for (;;) {
        if (out->len > 0u && out->data[out->len - 1u] == ' ') {
            out->len--;
            out->data[out->len] = '\0';
        } else if (out->len >= 3u
                   && (uint8_t)out->data[out->len - 3u] == 0xE2u
                   && (uint8_t)out->data[out->len - 2u] == 0x80u
                   && (uint8_t)out->data[out->len - 1u] == 0xA8u) {
            out->len -= 3u;
            out->data[out->len] = '\0';
        } else {
            break;
        }
    }

    if (out->len > 65535u) {
        out->len = utf8_safe_prefix_len(out->data, out->len, 65535u);
        out->data[out->len] = '\0';
    }
    return true;
}

static bool is_html_void_tag(const char *name, size_t len) {
    static const char *const k_voids[] = {
        "area", "base", "br", "col", "embed", "hr", "img",
        "input", "link", "meta", "param", "source", "track", "wbr"
    };
    for (size_t i = 0u; i < sizeof(k_voids) / sizeof(k_voids[0]); i++) {
        if (local_name_eq_ci(name, len, k_voids[i])) {
            return true;
        }
    }
    return false;
}

static bool is_html_block_tag(const char *name, size_t len) {
    static const char *const k_blocks[] = {
        "p", "div", "section", "article", "header", "footer", "main", "aside",
        "nav", "blockquote", "pre", "h1", "h2", "h3", "h4", "h5", "h6",
        "ul", "ol", "li", "dl", "dt", "dd", "table", "thead", "tbody", "tfoot",
        "tr", "figure", "figcaption", "address", "form", "fieldset", "details",
        "summary", "center", "hr"
    };
    for (size_t i = 0u; i < sizeof(k_blocks) / sizeof(k_blocks[0]); i++) {
        if (local_name_eq_ci(name, len, k_blocks[i])) {
            return true;
        }
    }
    return false;
}

static bool is_noteref_tag(const xml_tok_t *tok, str_buf_t *scratch) {
    if (!local_name_eq_ci(tok->ptr, tok->len, "a")) {
        return false;
    }
    if (xml_get_attr(tok, "epub:type", false, scratch) && token_list_has_ci(scratch->data, "noteref")) {
        return true;
    }
    if (xml_get_attr(tok, "type", true, scratch) && token_list_has_ci(scratch->data, "noteref")) {
        return true;
    }
    if (xml_get_attr(tok, "role", false, scratch) && token_list_has_ci(scratch->data, "doc-noteref")) {
        return true;
    }
    return false;
}

static bool is_footnote_def_tag(const xml_tok_t *tok, str_buf_t *scratch) {
    if (xml_get_attr(tok, "epub:type", false, scratch)
        && (token_list_has_ci(scratch->data, "footnote")
            || token_list_has_ci(scratch->data, "rearnote")
            || token_list_has_ci(scratch->data, "endnote"))) {
        return true;
    }
    if (xml_get_attr(tok, "role", false, scratch)
        && (token_list_has_ci(scratch->data, "doc-footnote")
            || token_list_has_ci(scratch->data, "doc-endnote"))) {
        return true;
    }
    return false;
}

static bool is_backlink_tag(const xml_tok_t *tok, str_buf_t *scratch) {
    if (!local_name_eq_ci(tok->ptr, tok->len, "a")) {
        return false;
    }
    if (xml_get_attr(tok, "epub:type", false, scratch) && token_list_has_ci(scratch->data, "backlink")) {
        return true;
    }
    if (xml_get_attr(tok, "role", false, scratch) && token_list_has_ci(scratch->data, "doc-backlink")) {
        return true;
    }
    return false;
}

/* Pass 1a: Collect all (target_zip_path, frag_id) referenced by <a epub:type="noteref" href="..."> */
static void prescan_noteref_links_in_file(mz_zip_archive *zip, const char *xhtml_path, fn_dict_t *dict) {
    size_t len = 0u;
    uint8_t *buf = epub_extract_entry(zip, xhtml_path, &len);
    if (buf == NULL) {
        return;
    }

    xml_lexer_t xl;
    xml_lexer_init(&xl, buf, len);
    xml_tok_t tok;
    str_buf_t scratch, href_sb, target_path, frag;
    memset(&scratch, 0, sizeof(scratch));
    memset(&href_sb, 0, sizeof(href_sb));
    memset(&target_path, 0, sizeof(target_path));
    memset(&frag, 0, sizeof(frag));

    while (xml_next_tok(&xl, &tok) != XML_TOK_EOF) {
        if (tok.kind == XML_TOK_TAG_OPEN) {
            if (!tok.self_closing
                && (local_name_eq_ci(tok.ptr, tok.len, "script") || local_name_eq_ci(tok.ptr, tok.len, "style"))) {
                xml_skip_raw_element(&xl, tok.ptr, tok.len);
                continue;
            }
            if (is_noteref_tag(&tok, &scratch)
                && xml_get_attr(&tok, "href", true, &href_sb)
                && resolve_href_and_frag(xhtml_path, href_sb.data, &target_path, &frag)
                && frag.len > 0u) {
                (void)fn_dict_upsert_target(dict, target_path.data, frag.data, false);
            }
        }
    }

    sb_free(&scratch);
    sb_free(&href_sb);
    sb_free(&target_path);
    sb_free(&frag);
    free(buf);
}

/* Pass 1b: Extract footnote definitions for <aside epub:type="footnote" id="..."> and targeted IDs */
static void extract_footnote_defs_in_file(mz_zip_archive *zip, const char *xhtml_path, fn_dict_t *dict) {
    size_t len = 0u;
    uint8_t *buf = epub_extract_entry(zip, xhtml_path, &len);
    if (buf == NULL) {
        return;
    }

    xml_lexer_t xl;
    xml_lexer_init(&xl, buf, len);
    xml_tok_t tok;

    str_buf_t scratch, id_sb, raw_fn, clean_fn, decoded_txt;
    memset(&scratch, 0, sizeof(scratch));
    memset(&id_sb, 0, sizeof(id_sb));
    memset(&raw_fn, 0, sizeof(raw_fn));
    memset(&clean_fn, 0, sizeof(clean_fn));
    memset(&decoded_txt, 0, sizeof(decoded_txt));

    fn_def_t *active_def = NULL;
    int active_depth     = 0;
    int backlink_depth   = 0;
    int footnotes_sec_depth = 0;

    while (xml_next_tok(&xl, &tok) != XML_TOK_EOF) {
        if (tok.kind == XML_TOK_TAG_OPEN) {
            bool is_void = tok.self_closing || is_html_void_tag(tok.ptr, tok.len);
            if (!is_void
                && (local_name_eq_ci(tok.ptr, tok.len, "script") || local_name_eq_ci(tok.ptr, tok.len, "style"))) {
                xml_skip_raw_element(&xl, tok.ptr, tok.len);
                continue;
            }

            if (footnotes_sec_depth > 0 && !is_void) {
                footnotes_sec_depth++;
            } else if (!is_void
                       && ((xml_get_attr(&tok, "epub:type", false, &scratch)
                            && (token_list_has_ci(scratch.data, "footnotes")
                                || token_list_has_ci(scratch.data, "endnotes")
                                || token_list_has_ci(scratch.data, "rearnotes")))
                           || (xml_get_attr(&tok, "role", false, &scratch)
                               && (token_list_has_ci(scratch.data, "doc-endnotes")
                                   || token_list_has_ci(scratch.data, "doc-footnotes"))))) {
                footnotes_sec_depth = 1;
            }

            if (active_def == NULL) {
                bool has_id = xml_get_attr(&tok, "id", false, &id_sb) && id_sb.len > 0u;
                if (!has_id && local_name_eq_ci(tok.ptr, tok.len, "a")) {
                    has_id = xml_get_attr(&tok, "name", false, &id_sb) && id_sb.len > 0u;
                }
                if (has_id && !is_void) {
                    bool explicit_fn = is_footnote_def_tag(&tok, &scratch);
                    fn_def_t *target = fn_dict_find(dict, xhtml_path, id_sb.data);
                    if (explicit_fn || (target != NULL && !is_noteref_tag(&tok, &scratch))) {
                        bool should_suppress = explicit_fn
                                            || footnotes_sec_depth > 0
                                            || local_name_eq_ci(tok.ptr, tok.len, "aside");
                        active_def = fn_dict_upsert_target(dict, xhtml_path, id_sb.data, should_suppress);
                        if (active_def != NULL && active_def->text == NULL) {
                            active_depth   = 1;
                            backlink_depth = 0;
                            sb_clear(&raw_fn);
                        } else {
                            active_def = NULL;
                        }
                        continue;
                    }
                }
            } else {
                if (backlink_depth > 0) {
                    if (!is_void) {
                        backlink_depth++;
                    }
                } else if (is_backlink_tag(&tok, &scratch)) {
                    if (!is_void) {
                        backlink_depth = 1;
                    }
                } else {
                    if (local_name_eq_ci(tok.ptr, tok.len, "br") || is_html_block_tag(tok.ptr, tok.len)) {
                        (void)sb_append_ch(&raw_fn, '\n');
                    }
                    if (!is_void) {
                        active_depth++;
                    }
                }
            }
        } else if (tok.kind == XML_TOK_TEXT) {
            if (active_def != NULL && backlink_depth == 0) {
                if (tok.is_cdata) {
                    (void)sb_append(&raw_fn, tok.ptr, tok.len);
                } else {
                    sb_clear(&decoded_txt);
                    if (decode_entities_to_sb(tok.ptr, tok.len, &decoded_txt)) {
                        (void)sb_append(&raw_fn, decoded_txt.data, decoded_txt.len);
                    }
                }
            }
        } else if (tok.kind == XML_TOK_TAG_CLOSE) {
            if (is_html_void_tag(tok.ptr, tok.len)) {
                continue;
            }
            if (footnotes_sec_depth > 0) {
                footnotes_sec_depth--;
            }
            if (active_def != NULL) {
                if (backlink_depth > 0) {
                    backlink_depth--;
                } else {
                    if (is_html_block_tag(tok.ptr, tok.len)) {
                        (void)sb_append_ch(&raw_fn, '\n');
                    }
                    active_depth--;
                    if (active_depth <= 0) {
                        if (clean_footnote_utf8(raw_fn.data != NULL ? raw_fn.data : "", raw_fn.len, &clean_fn)
                            && clean_fn.len > 0u) {
                            active_def->text = dup_cstr(clean_fn.data);
                        }
                        active_def   = NULL;
                        active_depth = 0;
                    }
                }
            }
        }
    }

    sb_free(&scratch);
    sb_free(&id_sb);
    sb_free(&raw_fn);
    sb_free(&clean_fn);
    sb_free(&decoded_txt);
    free(buf);
}

/* -------------------------------------------------------------------------
 * Paragraph-List IR for Streaming XHTML Spine Parsing (§4.3, §4.5)
 * ------------------------------------------------------------------------- */
typedef enum {
    PARA_TEXT        = 0,
    PARA_CODE        = 1,
    PARA_HR          = 2,
    PARA_BLOCK_IMAGE = 3
} para_kind_t;

typedef struct {
    uint32_t rel_off;
    uint32_t len;
    uint8_t  kind; /* IKB_SPAN_BOLD..IKB_SPAN_SUB */
} para_inl_span_t;

typedef struct {
    uint32_t rel_off;
    char    *text;
    uint16_t text_len;
} para_fn_t;

typedef struct {
    uint32_t               rel_off;
    const encoded_image_t *enc;
    char                  *alt;
    uint16_t               alt_len;
} para_img_t;

typedef struct {
    uint32_t rel_off;
    char    *id;
} para_anchor_t;

typedef struct {
    para_kind_t      kind;
    str_buf_t        text;
    uint8_t          heading_level; /* 1..6 for PARA_TEXT only */
    uint8_t          align;         /* IKB_ALIGN_* */
    uint8_t          quote_depth;   /* 0..EPUB2IKB_MAX_QUOTE_TRACK */
    uint32_t         quote_ids[EPUB2IKB_MAX_QUOTE_TRACK];
    uint32_t         pre_id;        /* non-zero for PARA_CODE */
    uint32_t         heading_id;
    uint32_t         align_id;

    para_inl_span_t *inl_spans;
    size_t           inl_count;
    size_t           inl_cap;

    para_fn_t       *fns;
    size_t           fn_count;
    size_t           fn_cap;

    para_img_t      *imgs;
    size_t           img_count;
    size_t           img_cap;

    para_anchor_t   *anchors;
    size_t           anchor_count;
    size_t           anchor_cap;
} ir_para_t;

static void ir_para_free(ir_para_t *p) {
    sb_free(&p->text);
    free(p->inl_spans);
    for (size_t i = 0u; i < p->fn_count; i++) {
        free(p->fns[i].text);
    }
    free(p->fns);
    for (size_t i = 0u; i < p->img_count; i++) {
        free(p->imgs[i].alt);
    }
    free(p->imgs);
    for (size_t i = 0u; i < p->anchor_count; i++) {
        free(p->anchors[i].id);
    }
    free(p->anchors);
    memset(p, 0, sizeof(*p));
}

typedef struct {
    ir_para_t *paras;
    size_t     count;
    size_t     cap;
} ir_doc_t;

static void ir_doc_free(ir_doc_t *doc) {
    for (size_t i = 0u; i < doc->count; i++) {
        ir_para_free(&doc->paras[i]);
    }
    free(doc->paras);
    memset(doc, 0, sizeof(*doc));
}

static bool ir_para_add_inl(ir_para_t *p, uint32_t rel_off, uint32_t len, uint8_t kind) {
    if (len == 0u) {
        return true;
    }
    if (p->inl_count == p->inl_cap) {
        size_t ncap = (p->inl_cap == 0u) ? 8u : p->inl_cap * 2u;
        para_inl_span_t *ns = (para_inl_span_t *)realloc(p->inl_spans, ncap * sizeof(para_inl_span_t));
        if (ns == NULL) return false;
        p->inl_spans = ns;
        p->inl_cap   = ncap;
    }
    p->inl_spans[p->inl_count].rel_off = rel_off;
    p->inl_spans[p->inl_count].len     = len;
    p->inl_spans[p->inl_count].kind    = kind;
    p->inl_count++;
    return true;
}

static bool ir_para_add_fn(ir_para_t *p, uint32_t rel_off, const char *text, size_t text_len) {
    if (text_len == 0u || text_len > 65535u) {
        return true;
    }
    if (p->fn_count == p->fn_cap) {
        size_t ncap = (p->fn_cap == 0u) ? 4u : p->fn_cap * 2u;
        para_fn_t *nf = (para_fn_t *)realloc(p->fns, ncap * sizeof(para_fn_t));
        if (nf == NULL) return false;
        p->fns    = nf;
        p->fn_cap = ncap;
    }
    char *cp = dup_cstr_len(text, text_len);
    if (cp == NULL) return false;
    p->fns[p->fn_count].rel_off  = rel_off;
    p->fns[p->fn_count].text     = cp;
    p->fns[p->fn_count].text_len = (uint16_t)text_len;
    p->fn_count++;
    return true;
}

static bool ir_para_add_img(ir_para_t *p, uint32_t rel_off, const encoded_image_t *enc,
                            const char *alt, size_t alt_len) {
    if (p->img_count == p->img_cap) {
        size_t ncap = (p->img_cap == 0u) ? 4u : p->img_cap * 2u;
        para_img_t *ni = (para_img_t *)realloc(p->imgs, ncap * sizeof(para_img_t));
        if (ni == NULL) return false;
        p->imgs    = ni;
        p->img_cap = ncap;
    }
    size_t safe_alt_len = utf8_safe_prefix_len(alt != NULL ? alt : "", alt_len, 1024u);
    char *acp = (safe_alt_len > 0u) ? dup_cstr_len(alt, safe_alt_len) : NULL;
    if (safe_alt_len > 0u && acp == NULL) return false;
    p->imgs[p->img_count].rel_off = rel_off;
    p->imgs[p->img_count].enc     = enc;
    p->imgs[p->img_count].alt     = acp;
    p->imgs[p->img_count].alt_len = (uint16_t)safe_alt_len;
    p->img_count++;
    return true;
}

static bool ir_para_add_anchor(ir_para_t *p, uint32_t rel_off, const char *id) {
    if (id == NULL || id[0] == '\0') {
        return true;
    }
    if (p->anchor_count == p->anchor_cap) {
        size_t ncap = (p->anchor_cap == 0u) ? 4u : p->anchor_cap * 2u;
        para_anchor_t *na = (para_anchor_t *)realloc(p->anchors, ncap * sizeof(para_anchor_t));
        if (na == NULL) return false;
        p->anchors    = na;
        p->anchor_cap = ncap;
    }
    char *cp = dup_cstr(id);
    if (cp == NULL) return false;
    p->anchors[p->anchor_count].rel_off = rel_off;
    p->anchors[p->anchor_count].id      = cp;
    p->anchor_count++;
    return true;
}

/* Inline style bit indices 0..6 */
enum {
    INL_BIT_BOLD      = 0,
    INL_BIT_ITALIC    = 1,
    INL_BIT_UNDERLINE = 2,
    INL_BIT_STRIKE    = 3,
    INL_BIT_CODE      = 4,
    INL_BIT_SUP       = 5,
    INL_BIT_SUB       = 6,
    INL_BIT_COUNT     = 7
};

static const uint8_t k_inl_bit_to_kind[INL_BIT_COUNT] = {
    IKB_SPAN_BOLD,
    IKB_SPAN_ITALIC,
    IKB_SPAN_UNDERLINE,
    IKB_SPAN_STRIKE,
    IKB_SPAN_INLINE_CODE,
    IKB_SPAN_SUP,
    IKB_SPAN_SUB
};

typedef struct {
    char     tag[24];
    bool     is_block;
    uint8_t  inl_bit_mask;
    uint8_t  heading_level;
    uint32_t heading_id;
    bool     is_quote;
    uint32_t quote_id;
    bool     is_pre;
    uint32_t pre_id;
    uint8_t  align;
    uint32_t align_id;
    bool     skip_text;
    bool     is_svg;
} xhtml_frame_t;

typedef struct {
    mz_zip_archive          *zip;
    const char              *xhtml_path;
    const fn_dict_t         *fn_dict;
    img_cache_t             *img_cache;
    const img_encode_opts_t *img_opts;

    xhtml_frame_t            stack[128];
    size_t                   stack_len;
    uint32_t                 next_elem_id;

    ir_doc_t                 doc;
    ir_para_t                cur;
    bool                     cur_active;
    bool                     cur_last_ascii_space;
    bool                     pre_just_opened;

    bool                     inl_open[INL_BIT_COUNT];
    uint32_t                 inl_start[INL_BIT_COUNT];

    char                   **pending_anchors;
    size_t                   pending_anchor_count;
    size_t                   pending_anchor_cap;
} xhtml_state_t;

static void xhtml_compute_context(const xhtml_state_t *st,
                                  bool *out_skip_text, bool *out_in_svg,
                                  bool *out_in_pre, uint32_t *out_pre_id,
                                  uint8_t *out_heading_lvl, uint32_t *out_heading_id,
                                  uint8_t *out_align, uint32_t *out_align_id,
                                  uint8_t *out_quote_depth, uint32_t *out_quote_ids,
                                  uint8_t *out_inl_mask, bool *out_in_inline_phrase) {
    bool skip_t = false, svg = false, pre = false, in_phrase = false;
    uint32_t pre_id = 0u, h_id = 0u, a_id = 0u;
    uint8_t h_lvl = 0u, aln = 0u, q_depth = 0u, inl_mask = 0u;

    for (size_t i = 0u; i < st->stack_len; i++) {
        const xhtml_frame_t *f = &st->stack[i];
        if (f->skip_text) skip_t = true;
        if (f->is_svg)    svg = true;
        if (f->is_pre) {
            pre    = true;
            pre_id = f->pre_id;
        }
        if (f->heading_level > 0u) {
            h_lvl = f->heading_level;
            h_id  = f->heading_id;
        }
        if (f->align > 0u) {
            aln  = f->align;
            a_id = f->align_id;
        }
        if (f->is_quote && q_depth < EPUB2IKB_MAX_QUOTE_TRACK) {
            out_quote_ids[q_depth++] = f->quote_id;
        }
        inl_mask |= f->inl_bit_mask;
        if (!f->is_block) {
            in_phrase = true;
        }
    }
    if (pre) {
        /* Inside <pre> (CODE_BLOCK), suppress redundant INLINE_CODE and HEADING */
        inl_mask &= (uint8_t)~(1u << INL_BIT_CODE);
        h_lvl = 0u;
        h_id  = 0u;
    }

    *out_skip_text        = skip_t;
    *out_in_svg           = svg;
    *out_in_pre           = pre;
    *out_pre_id           = pre_id;
    *out_heading_lvl      = h_lvl;
    *out_heading_id       = h_id;
    *out_align            = aln;
    *out_align_id         = a_id;
    *out_quote_depth      = q_depth;
    *out_inl_mask         = inl_mask;
    *out_in_inline_phrase = in_phrase;
}

static bool xhtml_queue_pending_anchor(xhtml_state_t *st, const char *id) {
    if (id == NULL || id[0] == '\0') {
        return true;
    }
    if (st->pending_anchor_count == st->pending_anchor_cap) {
        size_t ncap = (st->pending_anchor_cap == 0u) ? 8u : st->pending_anchor_cap * 2u;
        char **na = (char **)realloc(st->pending_anchors, ncap * sizeof(char *));
        if (na == NULL) return false;
        st->pending_anchors    = na;
        st->pending_anchor_cap = ncap;
    }
    char *cp = dup_cstr(id);
    if (cp == NULL) return false;
    st->pending_anchors[st->pending_anchor_count++] = cp;
    return true;
}

static bool xhtml_drain_pending_anchors_to(xhtml_state_t *st, ir_para_t *p, uint32_t rel_off) {
    for (size_t i = 0u; i < st->pending_anchor_count; i++) {
        bool ok = ir_para_add_anchor(p, rel_off, st->pending_anchors[i]);
        free(st->pending_anchors[i]);
        st->pending_anchors[i] = NULL;
        if (!ok) {
            st->pending_anchor_count = 0u;
            return false;
        }
    }
    st->pending_anchor_count = 0u;
    return true;
}

static bool xhtml_sync_inline_spans(xhtml_state_t *st, uint8_t desired_mask) {
    if (!st->cur_active) {
        return true;
    }
    uint32_t cur_off = (uint32_t)st->cur.text.len;
    for (int k = 0; k < INL_BIT_COUNT; k++) {
        bool want = (desired_mask & (1u << k)) != 0u;
        if (st->inl_open[k] && !want) {
            if (cur_off > st->inl_start[k]) {
                if (!ir_para_add_inl(&st->cur, st->inl_start[k], cur_off - st->inl_start[k], k_inl_bit_to_kind[k])) {
                    return false;
                }
            }
            st->inl_open[k] = false;
        } else if (!st->inl_open[k] && want) {
            st->inl_open[k]  = true;
            st->inl_start[k] = cur_off;
        }
    }
    return true;
}

static bool xhtml_doc_push_para(ir_doc_t *doc, const ir_para_t *src) {
    if (doc->count == doc->cap) {
        size_t ncap = (doc->cap == 0u) ? 32u : doc->cap * 2u;
        ir_para_t *np = (ir_para_t *)realloc(doc->paras, ncap * sizeof(ir_para_t));
        if (np == NULL) return false;
        doc->paras = np;
        doc->cap   = ncap;
    }
    doc->paras[doc->count++] = *src;
    return true;
}

static void xhtml_trim_cur_trailing_space(xhtml_state_t *st) {
    if (!st->cur_active || st->cur.kind == PARA_CODE) {
        return;
    }
    if (st->cur_last_ascii_space && st->cur.text.len > 0u && st->cur.text.data[st->cur.text.len - 1u] == ' ') {
        st->cur.text.len--;
        st->cur.text.data[st->cur.text.len] = '\0';
        st->cur_last_ascii_space = false;

        uint32_t max_off = (uint32_t)st->cur.text.len;
        for (int k = 0; k < INL_BIT_COUNT; k++) {
            if (st->inl_open[k] && st->inl_start[k] > max_off) {
                st->inl_start[k] = max_off;
            }
        }
        for (size_t i = 0u; i < st->cur.inl_count; i++) {
            if (st->cur.inl_spans[i].rel_off > max_off) {
                st->cur.inl_spans[i].rel_off = max_off;
                st->cur.inl_spans[i].len     = 0u;
            } else if (st->cur.inl_spans[i].rel_off + st->cur.inl_spans[i].len > max_off) {
                st->cur.inl_spans[i].len = max_off - st->cur.inl_spans[i].rel_off;
            }
        }
        for (size_t i = 0u; i < st->cur.fn_count; i++) {
            if (st->cur.fns[i].rel_off > max_off) {
                st->cur.fns[i].rel_off = max_off;
            }
        }
        for (size_t i = 0u; i < st->cur.anchor_count; i++) {
            if (st->cur.anchors[i].rel_off > max_off) {
                st->cur.anchors[i].rel_off = max_off;
            }
        }
    }
}

static bool xhtml_flush_cur_para(xhtml_state_t *st, bool allow_empty_code_line) {
    if (!st->cur_active) {
        return true;
    }

    xhtml_trim_cur_trailing_space(st);
    if (!xhtml_sync_inline_spans(st, 0u)) {
        return false;
    }

    /* If a PARA_TEXT has footnotes but zero visible characters, attach footnotes to previous
     * non-HR paragraph (or insert U+00A0) so no PARA_TEXT ever has text.len == 0 (which could
     * otherwise leave a trailing '\n' at chapter end!). */
    if (st->cur.kind == PARA_TEXT && st->cur.text.len == 0u && st->cur.fn_count > 0u) {
        if (st->doc.count > 0u && st->doc.paras[st->doc.count - 1u].kind != PARA_HR) {
            ir_para_t *prev = &st->doc.paras[st->doc.count - 1u];
            uint32_t pend = (uint32_t)prev->text.len;
            for (size_t i = 0u; i < st->cur.fn_count; i++) {
                if (!ir_para_add_fn(prev, pend, st->cur.fns[i].text, st->cur.fns[i].text_len)) {
                    ir_para_free(&st->cur);
                    st->cur_active = false;
                    return false;
                }
            }
            for (size_t i = 0u; i < st->cur.anchor_count; i++) {
                if (!ir_para_add_anchor(prev, pend, st->cur.anchors[i].id)) {
                    ir_para_free(&st->cur);
                    st->cur_active = false;
                    return false;
                }
            }
            ir_para_free(&st->cur);
            st->cur_active           = false;
            st->cur_last_ascii_space = false;
            return true;
        }
        if (!sb_append_utf8_cp(&st->cur.text, 0x00A0u)) {
            ir_para_free(&st->cur);
            st->cur_active = false;
            return false;
        }
    }

    bool keep = (st->cur.text.len > 0u)
             || (allow_empty_code_line && st->cur.kind == PARA_CODE);

    if (!keep) {
        /* Transfer any anchors recorded on this empty discarded paragraph back to pending_anchors */
        for (size_t i = 0u; i < st->cur.anchor_count; i++) {
            if (!xhtml_queue_pending_anchor(st, st->cur.anchors[i].id)) {
                ir_para_free(&st->cur);
                st->cur_active = false;
                return false;
            }
        }
        ir_para_free(&st->cur);
        st->cur_active           = false;
        st->cur_last_ascii_space = false;
        return true;
    }

    /* Strip any 0-length inline spans produced by trailing space trimming */
    size_t w = 0u;
    for (size_t i = 0u; i < st->cur.inl_count; i++) {
        if (st->cur.inl_spans[i].len > 0u) {
            st->cur.inl_spans[w++] = st->cur.inl_spans[i];
        }
    }
    st->cur.inl_count = w;

    if (!xhtml_doc_push_para(&st->doc, &st->cur)) {
        ir_para_free(&st->cur);
        st->cur_active = false;
        return false;
    }

    memset(&st->cur, 0, sizeof(st->cur));
    st->cur_active           = false;
    st->cur_last_ascii_space = false;
    memset(st->inl_open, 0, sizeof(st->inl_open));
    return true;
}

static bool xhtml_ensure_cur_para(xhtml_state_t *st) {
    bool skip_t, svg, in_pre, in_phrase;
    uint32_t pre_id, h_id, a_id, q_ids[EPUB2IKB_MAX_QUOTE_TRACK];
    uint8_t h_lvl, aln, q_depth, inl_mask;
    xhtml_compute_context(st, &skip_t, &svg, &in_pre, &pre_id,
                          &h_lvl, &h_id, &aln, &a_id, &q_depth, q_ids,
                          &inl_mask, &in_phrase);

    if (!st->cur_active) {
        memset(&st->cur, 0, sizeof(st->cur));
        st->cur.kind          = in_pre ? PARA_CODE : PARA_TEXT;
        st->cur.pre_id        = in_pre ? pre_id : 0u;
        st->cur.heading_level = in_pre ? 0u : h_lvl;
        st->cur.heading_id    = in_pre ? 0u : h_id;
        st->cur.align         = aln;
        st->cur.align_id      = a_id;
        st->cur.quote_depth   = q_depth;
        if (q_depth > 0u) {
            memcpy(st->cur.quote_ids, q_ids, (size_t)q_depth * sizeof(uint32_t));
        }
        st->cur_active           = true;
        st->cur_last_ascii_space = false;
        memset(st->inl_open, 0, sizeof(st->inl_open));
        if (!xhtml_drain_pending_anchors_to(st, &st->cur, 0u)) {
            return false;
        }
    }
    return xhtml_sync_inline_spans(st, inl_mask);
}

static void trim_trailing_empty_pre_lines(ir_doc_t *doc, uint32_t pre_id) {
    while (doc->count > 0u) {
        ir_para_t *last = &doc->paras[doc->count - 1u];
        if (last->kind == PARA_CODE && last->pre_id == pre_id
            && last->text.len == 0u && last->fn_count == 0u
            && last->img_count == 0u && last->anchor_count == 0u) {
            ir_para_free(last);
            doc->count--;
        } else {
            break;
        }
    }
}

static uint8_t parse_align_value(const char *val) {
    if (val == NULL) return 0u;
    if (str_icontains(val, "center")) return IKB_ALIGN_CENTER;
    if (str_icontains(val, "right"))  return IKB_ALIGN_RIGHT;
    if (str_icontains(val, "left"))   return IKB_ALIGN_LEFT;
    return 0u;
}

static uint8_t parse_style_text_align(const char *style) {
    if (style == NULL) return 0u;
    const char *p = style;
    while (*p != '\0') {
        while (*p != '\0' && (isspace((unsigned char)*p) || *p == ';')) {
            p++;
        }
        const char *kstart = p;
        while (*p != '\0' && *p != ':' && *p != ';') {
            p++;
        }
        size_t klen = (size_t)(p - kstart);
        while (klen > 0u && isspace((unsigned char)kstart[klen - 1u])) {
            klen--;
        }
        if (*p == ':') {
            p++;
            const char *vstart = p;
            while (*p != '\0' && *p != ';') {
                p++;
            }
            size_t vlen = (size_t)(p - vstart);
            if (slice_eq_ci(kstart, klen, "text-align")) {
                char vbuf[64];
                size_t clen = (vlen < sizeof(vbuf) - 1u) ? vlen : (sizeof(vbuf) - 1u);
                memcpy(vbuf, vstart, clen);
                vbuf[clen] = '\0';
                return parse_align_value(vbuf);
            }
        }
    }
    return 0u;
}

/* Peek ahead in lexer before next block boundary to see if non-whitespace inline text follows <img/> */
static bool peek_has_following_inline_text(const xml_lexer_t *xl_in) {
    xml_lexer_t xl = *xl_in;
    xml_tok_t tok;
    int steps = 0;
    while (steps++ < 24 && xml_next_tok(&xl, &tok) != XML_TOK_EOF) {
        if (tok.kind == XML_TOK_TAG_OPEN || tok.kind == XML_TOK_TAG_CLOSE) {
            if (is_html_block_tag(tok.ptr, tok.len)) {
                return false;
            }
        } else if (tok.kind == XML_TOK_TEXT) {
            for (size_t i = 0u; i < tok.len; i++) {
                if (!isspace((unsigned char)tok.ptr[i])) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool xhtml_emit_image_element(xhtml_state_t *st, const xml_lexer_t *xl_cur,
                                     const char *src_href, const char *alt_raw,
                                     const char *class_attr, const char *style_attr,
                                     const char *width_attr, const char *height_attr,
                                     bool force_block) {
    /* 1. Check qqreader-footnote inline footnote image convention */
    if (!force_block && class_attr != NULL && str_icontains(class_attr, "qqreader-footnote")) {
        if (alt_raw != NULL && alt_raw[0] != '\0') {
            str_buf_t clean_fn;
            memset(&clean_fn, 0, sizeof(clean_fn));
            if (clean_footnote_utf8(alt_raw, strlen(alt_raw), &clean_fn) && clean_fn.len > 0u) {
                if (!xhtml_ensure_cur_para(st)) {
                    sb_free(&clean_fn);
                    return false;
                }
                bool ok = ir_para_add_fn(&st->cur, (uint32_t)st->cur.text.len, clean_fn.data, clean_fn.len);
                sb_free(&clean_fn);
                return ok;
            }
            sb_free(&clean_fn);
        }
        return true;
    }

    if (src_href == NULL || src_href[0] == '\0') {
        return true;
    }

    str_buf_t img_zip_path, clean_alt;
    memset(&img_zip_path, 0, sizeof(img_zip_path));
    memset(&clean_alt, 0, sizeof(clean_alt));
    if (!resolve_href_and_frag(st->xhtml_path, src_href, &img_zip_path, NULL)) {
        sb_free(&img_zip_path);
        return true;
    }
    if (alt_raw != NULL && alt_raw[0] != '\0') {
        (void)clean_single_line_utf8(alt_raw, strlen(alt_raw), false, &clean_alt);
    }

    /* 2. Determine inline vs block image (§4.3(3) rule 2) */
    bool skip_t, svg, in_pre, in_phrase;
    uint32_t pre_id, h_id, a_id, q_ids[EPUB2IKB_MAX_QUOTE_TRACK];
    uint8_t h_lvl, aln, q_depth, inl_mask;
    xhtml_compute_context(st, &skip_t, &svg, &in_pre, &pre_id,
                          &h_lvl, &h_id, &aln, &a_id, &q_depth, q_ids,
                          &inl_mask, &in_phrase);

    bool is_inline = false;
    if (!force_block && !in_pre) {
        bool explicit_block = (class_attr != NULL
                               && (token_list_has_ci(class_attr, "block")
                                   || token_list_has_ci(class_attr, "fullpage")
                                   || token_list_has_ci(class_attr, "illust")))
                           || (style_attr != NULL
                               && (str_icontains(style_attr, "display:block")
                                   || str_icontains(style_attr, "display: block")));
        bool explicit_inline = !explicit_block
                            && ((class_attr != NULL
                                 && (token_list_has_ci(class_attr, "inline")
                                     || token_list_has_ci(class_attr, "s-pic")
                                     || token_list_has_ci(class_attr, "em-pic")
                                     || token_list_has_ci(class_attr, "icon")))
                                || (style_attr != NULL
                                    && (str_icontains(style_attr, "display:inline")
                                        || str_icontains(style_attr, "display: inline"))));
        if (explicit_inline) {
            is_inline = true;
        } else if (!explicit_block) {
            bool inline_ctx = (h_lvl > 0u) || in_phrase
                           || (st->cur_active && st->cur.text.len > 0u)
                           || peek_has_following_inline_text(xl_cur);
            if (inline_ctx) {
                uint16_t aw = 0u, ah = 0u;
                if (width_attr != NULL) {
                    unsigned long v = strtoul(width_attr, NULL, 10);
                    if (v > 0ul && v <= 65535ul) aw = (uint16_t)v;
                }
                if (height_attr != NULL) {
                    unsigned long v = strtoul(height_attr, NULL, 10);
                    if (v > 0ul && v <= 65535ul) ah = (uint16_t)v;
                }
                uint16_t pw = aw, ph = ah;
                if (pw == 0u || ph == 0u) {
                    uint16_t iw = 0u, ih = 0u;
                    if (probe_zip_image_dims(st->zip, img_zip_path.data, &iw, &ih) && iw > 0u && ih > 0u) {
                        if (pw == 0u && ph == 0u) {
                            pw = iw;
                            ph = ih;
                        } else if (pw > 0u) {
                            uint32_t scaled_h = ((uint32_t)ih * (uint32_t)pw + (uint32_t)iw / 2u) / (uint32_t)iw;
                            ph = (scaled_h == 0u) ? 1u : (uint16_t)(scaled_h > 65535u ? 65535u : scaled_h);
                        } else {
                            uint32_t scaled_w = ((uint32_t)iw * (uint32_t)ph + (uint32_t)ih / 2u) / (uint32_t)ih;
                            pw = (scaled_w == 0u) ? 1u : (uint16_t)(scaled_w > 65535u ? 65535u : scaled_w);
                        }
                    } else if (pw > 0u) {
                        ph = pw;
                    } else if (ph > 0u) {
                        pw = ph;
                    }
                }
                if (pw > 0u && ph > 0u && pw <= EPUB2IKB_INLINE_MAX_W && ph <= EPUB2IKB_INLINE_MAX_H) {
                    is_inline = true;
                }
            }
        }
    }

    const encoded_image_t *enc = img_cache_get_or_encode(
        st->img_cache, st->zip, img_zip_path.data, is_inline, st->img_opts
    );
    sb_free(&img_zip_path);
    if (enc == NULL) {
        sb_free(&clean_alt);
        return false;
    }

    if (is_inline) {
        if (!xhtml_ensure_cur_para(st)) {
            sb_free(&clean_alt);
            return false;
        }
        uint32_t rel_off = (uint32_t)st->cur.text.len;
        if (!sb_append_utf8_cp(&st->cur.text, 0xFFFCu)
            || !ir_para_add_img(&st->cur, rel_off, enc, clean_alt.data, clean_alt.len)) {
            sb_free(&clean_alt);
            return false;
        }
        st->cur_last_ascii_space = false;
        sb_free(&clean_alt);
        return true;
    }

    /* Block image: flush current paragraph and emit standalone PARA_BLOCK_IMAGE (no HEADING / CODE_BLOCK!) */
    if (!xhtml_flush_cur_para(st, false)) {
        sb_free(&clean_alt);
        return false;
    }
    ir_para_t bpara;
    memset(&bpara, 0, sizeof(bpara));
    bpara.kind        = PARA_BLOCK_IMAGE;
    bpara.align       = aln;
    bpara.align_id    = a_id;
    bpara.quote_depth = q_depth;
    if (q_depth > 0u) {
        memcpy(bpara.quote_ids, q_ids, (size_t)q_depth * sizeof(uint32_t));
    }
    if (!xhtml_drain_pending_anchors_to(st, &bpara, 0u)
        || !sb_append_utf8_cp(&bpara.text, 0xFFFCu)
        || !ir_para_add_img(&bpara, 0u, enc, clean_alt.data, clean_alt.len)
        || !xhtml_doc_push_para(&st->doc, &bpara)) {
        ir_para_free(&bpara);
        sb_free(&clean_alt);
        return false;
    }
    sb_free(&clean_alt);
    return true;
}

static bool xhtml_append_text_slice(xhtml_state_t *st, const char *s, size_t len, bool is_cdata) {
    bool skip_t, svg, in_pre, in_phrase;
    uint32_t pre_id, h_id, a_id, q_ids[EPUB2IKB_MAX_QUOTE_TRACK];
    uint8_t h_lvl, aln, q_depth, inl_mask;
    xhtml_compute_context(st, &skip_t, &svg, &in_pre, &pre_id,
                          &h_lvl, &h_id, &aln, &a_id, &q_depth, q_ids,
                          &inl_mask, &in_phrase);

    if (skip_t || svg || len == 0u) {
        return true;
    }

    str_buf_t dec;
    memset(&dec, 0, sizeof(dec));
    const char *txt = s;
    size_t tlen = len;
    if (!is_cdata) {
        if (!decode_entities_to_sb(s, len, &dec)) {
            sb_free(&dec);
            return false;
        }
        txt  = (dec.data != NULL) ? dec.data : "";
        tlen = dec.len;
    }

    size_t pos = 0u;
    while (pos < tlen) {
        uint32_t cp = 0u;
        size_t adv = utf8_decode_forgiving((const uint8_t *)txt + pos, tlen - pos, &cp);
        pos += adv;

        if (in_pre) {
            if (cp == 0x0Du) {
                if (pos < tlen && txt[pos] == '\n') {
                    pos++;
                }
                cp = 0x0Au;
            } else if (cp == 0x2029u) {
                cp = 0x0Au;
            }

            if (cp == 0x0Au) {
                if (st->pre_just_opened && (!st->cur_active || st->cur.text.len == 0u)) {
                    /* HTML5 <pre> rule: eat single leading newline immediately after <pre> */
                    st->pre_just_opened = false;
                    continue;
                }
                st->pre_just_opened = false;
                if (!xhtml_ensure_cur_para(st) || !xhtml_flush_cur_para(st, true)) {
                    sb_free(&dec);
                    return false;
                }
                continue;
            }
            st->pre_just_opened = false;

            if (cp != 0x09u && (cp < 0x20u || (cp >= 0x7Fu && cp <= 0x9Fu) || should_strip_non_display_cp(cp))) {
                continue;
            }
            if (!xhtml_ensure_cur_para(st) || !sb_append_utf8_cp(&st->cur.text, cp)) {
                sb_free(&dec);
                return false;
            }
            continue;
        }

        /* Normal HTML whitespace collapsing flow outside <pre> */
        if (cp == 0x20u || cp == 0x09u || cp == 0x0Au || cp == 0x0Du || cp == 0x0Cu || cp == 0x2029u) {
            if (st->cur_active && st->cur.text.len > 0u && !st->cur_last_ascii_space) {
                /* Skip trailing-space insertion if paragraph currently ends with U+2028 soft break */
                bool after_soft_br = (st->cur.text.len >= 3u
                    && (uint8_t)st->cur.text.data[st->cur.text.len - 3u] == 0xE2u
                    && (uint8_t)st->cur.text.data[st->cur.text.len - 2u] == 0x80u
                    && (uint8_t)st->cur.text.data[st->cur.text.len - 1u] == 0xA8u);
                if (!after_soft_br) {
                    if (!xhtml_sync_inline_spans(st, inl_mask) || !sb_append_ch(&st->cur.text, ' ')) {
                        sb_free(&dec);
                        return false;
                    }
                    st->cur_last_ascii_space = true;
                }
            }
            continue;
        }

        if (cp < 0x20u || (cp >= 0x7Fu && cp <= 0x9Fu) || should_strip_non_display_cp(cp)) {
            continue;
        }

        if (!xhtml_ensure_cur_para(st) || !sb_append_utf8_cp(&st->cur.text, cp)) {
            sb_free(&dec);
            return false;
        }
        st->cur_last_ascii_space = false;
    }

    sb_free(&dec);
    return true;
}

static uint8_t tag_inline_bit_mask(const char *name, size_t len) {
    if (local_name_eq_ci(name, len, "b") || local_name_eq_ci(name, len, "strong")) {
        return (uint8_t)(1u << INL_BIT_BOLD);
    }
    if (local_name_eq_ci(name, len, "i") || local_name_eq_ci(name, len, "em")) {
        return (uint8_t)(1u << INL_BIT_ITALIC);
    }
    if (local_name_eq_ci(name, len, "u")) {
        return (uint8_t)(1u << INL_BIT_UNDERLINE);
    }
    if (local_name_eq_ci(name, len, "s") || local_name_eq_ci(name, len, "del")
        || local_name_eq_ci(name, len, "strike")) {
        return (uint8_t)(1u << INL_BIT_STRIKE);
    }
    if (local_name_eq_ci(name, len, "code") || local_name_eq_ci(name, len, "tt")) {
        return (uint8_t)(1u << INL_BIT_CODE);
    }
    if (local_name_eq_ci(name, len, "sup")) {
        return (uint8_t)(1u << INL_BIT_SUP);
    }
    if (local_name_eq_ci(name, len, "sub")) {
        return (uint8_t)(1u << INL_BIT_SUB);
    }
    return 0u;
}

static uint8_t tag_heading_level(const char *name, size_t len) {
    const char *colon = (const char *)memchr(name, ':', len);
    if (colon != NULL) {
        size_t off = (size_t)(colon - name) + 1u;
        name += off;
        len  -= off;
    }
    if (len == 2u && (name[0] == 'h' || name[0] == 'H') && name[1] >= '1' && name[1] <= '6') {
        return (uint8_t)(name[1] - '0');
    }
    return 0u;
}

static bool parse_xhtml_spine_to_ir(mz_zip_archive *zip, const char *xhtml_path,
                                    const fn_dict_t *fn_dict, img_cache_t *img_cache,
                                    const img_encode_opts_t *img_opts,
                                    ir_doc_t *out_doc, char ***out_trail_anchors, size_t *out_trail_count) {
    memset(out_doc, 0, sizeof(*out_doc));
    *out_trail_anchors = NULL;
    *out_trail_count   = 0u;

    size_t xml_len = 0u;
    uint8_t *xml = epub_extract_entry(zip, xhtml_path, &xml_len);
    if (xml == NULL) {
        return true; /* Missing/empty spine file skipped gracefully */
    }

    xhtml_state_t st;
    memset(&st, 0, sizeof(st));
    st.zip          = zip;
    st.xhtml_path   = xhtml_path;
    st.fn_dict      = fn_dict;
    st.img_cache    = img_cache;
    st.img_opts     = img_opts;
    st.next_elem_id = 1u;

    xml_lexer_t xl;
    xml_lexer_init(&xl, xml, xml_len);
    xml_tok_t tok;

    str_buf_t scratch, id_sb, href_sb, alt_sb, cls_sb, style_sb, w_sb, h_sb, tpath_sb, frag_sb;
    memset(&scratch, 0, sizeof(scratch));
    memset(&id_sb, 0, sizeof(id_sb));
    memset(&href_sb, 0, sizeof(href_sb));
    memset(&alt_sb, 0, sizeof(alt_sb));
    memset(&cls_sb, 0, sizeof(cls_sb));
    memset(&style_sb, 0, sizeof(style_sb));
    memset(&w_sb, 0, sizeof(w_sb));
    memset(&h_sb, 0, sizeof(h_sb));
    memset(&tpath_sb, 0, sizeof(tpath_sb));
    memset(&frag_sb, 0, sizeof(frag_sb));

    bool ok = true;

    while (ok && xml_next_tok(&xl, &tok) != XML_TOK_EOF) {
        if (tok.kind == XML_TOK_TEXT) {
            ok = xhtml_append_text_slice(&st, tok.ptr, tok.len, tok.is_cdata);
            continue;
        }

        if (tok.kind == XML_TOK_TAG_OPEN) {
            bool is_void = tok.self_closing || is_html_void_tag(tok.ptr, tok.len);

            if (!is_void
                && (local_name_eq_ci(tok.ptr, tok.len, "script") || local_name_eq_ci(tok.ptr, tok.len, "style"))) {
                xml_skip_raw_element(&xl, tok.ptr, tok.len);
                continue;
            }

            bool skip_t, svg, in_pre, in_phrase;
            uint32_t pre_id, h_id, a_id, q_ids[EPUB2IKB_MAX_QUOTE_TRACK];
            uint8_t h_lvl, aln, q_depth, inl_mask;
            xhtml_compute_context(&st, &skip_t, &svg, &in_pre, &pre_id,
                                  &h_lvl, &h_id, &aln, &a_id, &q_depth, q_ids,
                                  &inl_mask, &in_phrase);

            /* Record element id="..." / <a name="..."> anchor */
            if (!local_name_eq_ci(tok.ptr, tok.len, "head")
                && !local_name_eq_ci(tok.ptr, tok.len, "meta")
                && !local_name_eq_ci(tok.ptr, tok.len, "link")) {
                bool has_id = xml_get_attr(&tok, "id", false, &id_sb) && id_sb.len > 0u;
                if (!has_id && local_name_eq_ci(tok.ptr, tok.len, "a")) {
                    has_id = xml_get_attr(&tok, "name", false, &id_sb) && id_sb.len > 0u;
                }
                if (has_id) {
                    bool is_blk = is_html_block_tag(tok.ptr, tok.len);
                    if (!is_blk && st.cur_active && st.cur.text.len > 0u) {
                        ok = ir_para_add_anchor(&st.cur, (uint32_t)st.cur.text.len, id_sb.data);
                    } else {
                        if (is_blk) {
                            ok = xhtml_flush_cur_para(&st, false);
                        }
                        if (ok) {
                            ok = xhtml_queue_pending_anchor(&st, id_sb.data);
                        }
                    }
                    if (!ok) break;
                }
            }

            /* Separate table cells on the same row with a space */
            if (!skip_t && !svg
                && (local_name_eq_ci(tok.ptr, tok.len, "td") || local_name_eq_ci(tok.ptr, tok.len, "th"))) {
                if (st.cur_active && st.cur.text.len > 0u && !st.cur_last_ascii_space) {
                    ok = sb_append_ch(&st.cur.text, ' ');
                    st.cur_last_ascii_space = true;
                    if (!ok) break;
                }
            }

            /* Handle <br/> -> U+2028 */
            if (local_name_eq_ci(tok.ptr, tok.len, "br")) {
                if (!skip_t && !svg) {
                    if (in_pre) {
                        st.pre_just_opened = false;
                        ok = xhtml_ensure_cur_para(&st) && xhtml_flush_cur_para(&st, true);
                    } else {
                        xhtml_trim_cur_trailing_space(&st);
                        ok = xhtml_ensure_cur_para(&st) && sb_append_utf8_cp(&st.cur.text, 0x2028u);
                        st.cur_last_ascii_space = false;
                    }
                }
                continue;
            }

            /* Handle <hr/> -> empty paragraph + IKB_SPAN_HR */
            if (local_name_eq_ci(tok.ptr, tok.len, "hr")) {
                if (!skip_t && !svg) {
                    ok = xhtml_flush_cur_para(&st, false);
                    if (ok && (st.doc.count == 0u || st.doc.paras[st.doc.count - 1u].kind != PARA_HR)) {
                        ir_para_t hr_p;
                        memset(&hr_p, 0, sizeof(hr_p));
                        hr_p.kind        = PARA_HR;
                        hr_p.quote_depth = q_depth;
                        if (q_depth > 0u) {
                            memcpy(hr_p.quote_ids, q_ids, (size_t)q_depth * sizeof(uint32_t));
                        }
                        ok = xhtml_drain_pending_anchors_to(&st, &hr_p, 0u)
                          && xhtml_doc_push_para(&st.doc, &hr_p);
                        if (!ok) {
                            ir_para_free(&hr_p);
                        }
                    }
                }
                continue;
            }

            /* Handle <img .../> and <svg><image href/xlink:href="..."/></svg> */
            bool is_img_tag     = local_name_eq_ci(tok.ptr, tok.len, "img");
            bool is_svg_img_tag = svg && local_name_eq_ci(tok.ptr, tok.len, "image");
            if (!skip_t && (is_img_tag || is_svg_img_tag)) {
                bool got_src = is_img_tag ? xml_get_attr(&tok, "src", false, &href_sb)
                                          : xml_get_attr(&tok, "href", true, &href_sb);
                (void)xml_get_attr(&tok, "alt", false, &alt_sb);
                (void)xml_get_attr(&tok, "class", false, &cls_sb);
                (void)xml_get_attr(&tok, "style", false, &style_sb);
                (void)xml_get_attr(&tok, "width", false, &w_sb);
                (void)xml_get_attr(&tok, "height", false, &h_sb);
                if (got_src || (is_img_tag && cls_sb.len > 0u)) {
                    ok = xhtml_emit_image_element(
                        &st, &xl,
                        got_src ? href_sb.data : "",
                        alt_sb.len > 0u ? alt_sb.data : "",
                        cls_sb.len > 0u ? cls_sb.data : NULL,
                        style_sb.len > 0u ? style_sb.data : NULL,
                        w_sb.len > 0u ? w_sb.data : NULL,
                        h_sb.len > 0u ? h_sb.data : NULL,
                        is_svg_img_tag
                    );
                }
                if (is_void) {
                    continue;
                }
            }

            /* Handle EPUB <a epub:type="noteref" href="...#id"> */
            bool suppress_noteref_label = false;
            if (!skip_t && !svg && is_noteref_tag(&tok, &scratch)) {
                if (xml_get_attr(&tok, "href", true, &href_sb)
                    && resolve_href_and_frag(xhtml_path, href_sb.data, &tpath_sb, &frag_sb)
                    && frag_sb.len > 0u) {
                    const fn_def_t *def = fn_dict_find(fn_dict, tpath_sb.data, frag_sb.data);
                    if (def != NULL && def->text != NULL && def->text[0] != '\0') {
                        ok = xhtml_ensure_cur_para(&st)
                          && ir_para_add_fn(&st.cur, (uint32_t)st.cur.text.len, def->text, strlen(def->text));
                        suppress_noteref_label = true;
                        if (!ok) break;
                    }
                }
            }

            if (is_void) {
                continue;
            }

            /* Check if this element is a suppressed footnote definition or <head>/<noscript>/<title>/<svg> */
            bool elem_skip_text = suppress_noteref_label
                               || local_name_eq_ci(tok.ptr, tok.len, "head")
                               || local_name_eq_ci(tok.ptr, tok.len, "title")
                               || local_name_eq_ci(tok.ptr, tok.len, "noscript")
                               || local_name_eq_ci(tok.ptr, tok.len, "template")
                               || is_footnote_def_tag(&tok, &scratch);

            if (!elem_skip_text && xml_get_attr(&tok, "id", false, &id_sb) && id_sb.len > 0u) {
                const fn_def_t *def = fn_dict_find(fn_dict, xhtml_path, id_sb.data);
                if (def != NULL && def->suppress_body && def->text != NULL) {
                    elem_skip_text = true;
                }
            }

            bool is_blk = is_html_block_tag(tok.ptr, tok.len);
            if (is_blk) {
                ok = xhtml_flush_cur_para(&st, false);
                if (!ok) break;
            }

            if (st.stack_len < sizeof(st.stack) / sizeof(st.stack[0])) {
                xhtml_frame_t *f = &st.stack[st.stack_len++];
                memset(f, 0, sizeof(*f));
                const char *colon = (const char *)memchr(tok.ptr, ':', tok.len);
                const char *lname = (colon != NULL) ? (colon + 1) : tok.ptr;
                size_t llen = (colon != NULL) ? (tok.len - (size_t)(colon - tok.ptr) - 1u) : tok.len;
                size_t cpy = (llen < sizeof(f->tag) - 1u) ? llen : (sizeof(f->tag) - 1u);
                for (size_t i = 0u; i < cpy; i++) {
                    f->tag[i] = (char)tolower((unsigned char)lname[i]);
                }
                f->tag[cpy]      = '\0';
                f->is_block      = is_blk;
                f->inl_bit_mask  = tag_inline_bit_mask(tok.ptr, tok.len);
                f->heading_level = tag_heading_level(tok.ptr, tok.len);
                if (f->heading_level > 0u) {
                    f->heading_id = st.next_elem_id++;
                }
                if (local_name_eq_ci(tok.ptr, tok.len, "blockquote")) {
                    f->is_quote = true;
                    f->quote_id = st.next_elem_id++;
                }
                if (local_name_eq_ci(tok.ptr, tok.len, "pre")) {
                    f->is_pre          = true;
                    f->pre_id          = st.next_elem_id++;
                    st.pre_just_opened = true;
                }
                if (local_name_eq_ci(tok.ptr, tok.len, "center")) {
                    f->align    = IKB_ALIGN_CENTER;
                    f->align_id = st.next_elem_id++;
                }
                if (xml_get_attr(&tok, "align", false, &scratch) && scratch.len > 0u) {
                    uint8_t av = parse_align_value(scratch.data);
                    if (av > 0u) {
                        f->align    = av;
                        f->align_id = st.next_elem_id++;
                    }
                }
                if (xml_get_attr(&tok, "style", false, &style_sb) && style_sb.len > 0u) {
                    uint8_t av = parse_style_text_align(style_sb.data);
                    if (av > 0u) {
                        f->align    = av;
                        f->align_id = st.next_elem_id++;
                    }
                }
                f->skip_text = elem_skip_text;
                f->is_svg    = local_name_eq_ci(tok.ptr, tok.len, "svg");

                if (st.cur_active && !is_blk) {
                    uint8_t new_mask = (uint8_t)(inl_mask | f->inl_bit_mask);
                    if (in_pre || f->is_pre) {
                        new_mask &= (uint8_t)~(1u << INL_BIT_CODE);
                    }
                    ok = xhtml_sync_inline_spans(&st, new_mask);
                }
            }
            continue;
        }

        if (tok.kind == XML_TOK_TAG_CLOSE) {
            if (is_html_void_tag(tok.ptr, tok.len)) {
                continue;
            }
            const char *colon = (const char *)memchr(tok.ptr, ':', tok.len);
            const char *lname = (colon != NULL) ? (colon + 1) : tok.ptr;
            size_t llen = (colon != NULL) ? (tok.len - (size_t)(colon - tok.ptr) - 1u) : tok.len;

            /* Find nearest matching open tag on stack (tolerates misnested HTML) */
            int match_idx = -1;
            for (int i = (int)st.stack_len - 1; i >= 0; i--) {
                if (slice_eq_ci(lname, llen, st.stack[i].tag)) {
                    match_idx = i;
                    break;
                }
            }
            if (match_idx >= 0) {
                bool any_block_closed = false;
                uint32_t closed_pre_id = 0u;
                for (size_t i = (size_t)match_idx; i < st.stack_len; i++) {
                    if (st.stack[i].is_block) {
                        any_block_closed = true;
                    }
                    if (st.stack[i].is_pre) {
                        closed_pre_id = st.stack[i].pre_id;
                    }
                }
                if (any_block_closed) {
                    ok = xhtml_flush_cur_para(&st, false);
                    if (!ok) break;
                }
                st.stack_len = (size_t)match_idx;
                if (closed_pre_id != 0u) {
                    st.pre_just_opened = false;
                    trim_trailing_empty_pre_lines(&st.doc, closed_pre_id);
                }
                if (st.cur_active) {
                    bool skip_t, svg, in_pre, in_phrase;
                    uint32_t pre_id, h_id, a_id, q_ids[EPUB2IKB_MAX_QUOTE_TRACK];
                    uint8_t h_lvl, aln, q_depth, inl_mask;
                    xhtml_compute_context(&st, &skip_t, &svg, &in_pre, &pre_id,
                                          &h_lvl, &h_id, &aln, &a_id, &q_depth, q_ids,
                                          &inl_mask, &in_phrase);
                    ok = xhtml_sync_inline_spans(&st, inl_mask);
                }
            } else if (is_html_block_tag(tok.ptr, tok.len)) {
                ok = xhtml_flush_cur_para(&st, false);
            }
        }
    }

    if (ok) {
        ok = xhtml_flush_cur_para(&st, false);
    }

    /* §4.3(1) rule 5 & §4.5 rule 1: drop trailing decorative <hr/> or trailing empty <pre> lines at chapter end! */
    while (st.doc.count > 0u
           && (st.doc.paras[st.doc.count - 1u].kind == PARA_HR
               || (st.doc.paras[st.doc.count - 1u].kind == PARA_CODE
                   && st.doc.paras[st.doc.count - 1u].text.len == 0u))) {
        ir_para_t *tail = &st.doc.paras[st.doc.count - 1u];
        for (size_t i = 0u; i < tail->anchor_count; i++) {
            (void)xhtml_queue_pending_anchor(&st, tail->anchors[i].id);
        }
        ir_para_free(tail);
        st.doc.count--;
    }

    /* Attach any trailing anchors to the end of the last paragraph (or return them if empty spine) */
    if (ok && st.pending_anchor_count > 0u) {
        if (st.doc.count > 0u) {
            ir_para_t *last = &st.doc.paras[st.doc.count - 1u];
            ok = xhtml_drain_pending_anchors_to(&st, last, (uint32_t)last->text.len);
        } else {
            *out_trail_anchors      = st.pending_anchors;
            *out_trail_count        = st.pending_anchor_count;
            st.pending_anchors      = NULL;
            st.pending_anchor_count = 0u;
        }
    }

    for (size_t i = 0u; i < st.pending_anchor_count; i++) {
        free(st.pending_anchors[i]);
    }
    free(st.pending_anchors);
    ir_para_free(&st.cur);

    sb_free(&scratch);
    sb_free(&id_sb);
    sb_free(&href_sb);
    sb_free(&alt_sb);
    sb_free(&cls_sb);
    sb_free(&style_sb);
    sb_free(&w_sb);
    sb_free(&h_sb);
    sb_free(&tpath_sb);
    sb_free(&frag_sb);
    free(xml);

    if (!ok) {
        ir_doc_free(&st.doc);
        return false;
    }
    *out_doc = st.doc;
    return true;
}

/* -------------------------------------------------------------------------
 * IR Serialization to IKC1 Chapters, Anchor Map, and Oversize Splitting
 * ------------------------------------------------------------------------- */
typedef struct {
    char    *zip_path;
    char    *frag_id;       /* "" for spine start */
    uint32_t chapter_index;
    uint32_t text_offset;
} anchor_entry_t;

typedef struct {
    anchor_entry_t *items;
    size_t          count;
    size_t          cap;
} anchor_map_t;

static void anchor_map_free(anchor_map_t *m) {
    for (size_t i = 0u; i < m->count; i++) {
        free(m->items[i].zip_path);
        free(m->items[i].frag_id);
    }
    free(m->items);
    memset(m, 0, sizeof(*m));
}

static bool anchor_map_add(anchor_map_t *m, const char *zip_path, const char *frag_id,
                           uint32_t ch_idx, uint32_t text_off) {
    if (m->count == m->cap) {
        size_t ncap = (m->cap == 0u) ? 64u : m->cap * 2u;
        anchor_entry_t *ni = (anchor_entry_t *)realloc(m->items, ncap * sizeof(anchor_entry_t));
        if (ni == NULL) return false;
        m->items = ni;
        m->cap   = ncap;
    }
    m->items[m->count].zip_path      = dup_cstr(zip_path);
    m->items[m->count].frag_id       = dup_cstr(frag_id != NULL ? frag_id : "");
    m->items[m->count].chapter_index = ch_idx;
    m->items[m->count].text_offset   = text_off;
    if (m->items[m->count].zip_path == NULL || m->items[m->count].frag_id == NULL) {
        free(m->items[m->count].zip_path);
        free(m->items[m->count].frag_id);
        return false;
    }
    m->count++;
    return true;
}

static const anchor_entry_t *anchor_map_find(const anchor_map_t *m, const char *zip_path, const char *frag_id) {
    const char *f = (frag_id != NULL) ? frag_id : "";
    for (size_t i = 0u; i < m->count; i++) {
        if (strcmp(m->items[i].zip_path, zip_path) == 0
            && strcmp(m->items[i].frag_id, f) == 0) {
            return &m->items[i];
        }
    }
    return NULL;
}

/* Canonical span comparator: (text_offset ASC, length DESC, kind ASC, arg ASC) */
static int cmp_ikb_spans(const void *pa, const void *pb) {
    const ikb_span_t *a = (const ikb_span_t *)pa;
    const ikb_span_t *b = (const ikb_span_t *)pb;
    if (a->text_offset != b->text_offset) {
        return (a->text_offset < b->text_offset) ? -1 : 1;
    }
    if (a->length != b->length) {
        return (a->length > b->length) ? -1 : 1;
    }
    if (a->kind != b->kind) {
        return (a->kind < b->kind) ? -1 : 1;
    }
    if (a->arg != b->arg) {
        return (a->arg < b->arg) ? -1 : 1;
    }
    return 0;
}

static bool push_span_dyn(ikb_span_t **arr, uint32_t *cnt, uint32_t *cap,
                          uint32_t off, uint32_t len, uint8_t kind, uint8_t arg) {
    if (*cnt == *cap) {
        uint32_t ncap = (*cap == 0u) ? 32u : (*cap) * 2u;
        ikb_span_t *ns = (ikb_span_t *)realloc(*arr, (size_t)ncap * sizeof(ikb_span_t));
        if (ns == NULL) return false;
        *arr = ns;
        *cap = ncap;
    }
    (*arr)[*cnt].text_offset = off;
    (*arr)[*cnt].length      = len;
    (*arr)[*cnt].kind        = kind;
    (*arr)[*cnt].arg         = arg;
    (*arr)[*cnt].flags       = 0u;
    (*cnt)++;
    return true;
}

typedef struct {
    const encoded_image_t **blobs;
    uint16_t                count;
} ch_blob_emit_ctx_t;

static ikb_err_t emit_ch_image_blob_cb(uint16_t image_index, ikb_sink_fn write_fn, void *sink, void *ctx) {
    const ch_blob_emit_ctx_t *ec = (const ch_blob_emit_ctx_t *)ctx;
    if (image_index >= ec->count || ec->blobs[image_index] == NULL || ec->blobs[image_index]->blob == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    return write_fn(sink, ec->blobs[image_index]->blob, ec->blobs[image_index]->blob_size);
}

typedef struct {
    ikb_grow_io_t ikc_buf;
} built_ch_t;

static bool serialize_ir_slice_to_ikc(const ir_para_t *paras, size_t count,
                                      const char *xhtml_path, uint32_t chapter_index, bool raw_text,
                                      anchor_map_t *anchors, built_ch_t *out_ch) {
    str_buf_t text_sb;
    memset(&text_sb, 0, sizeof(text_sb));

    uint32_t *para_offs = (uint32_t *)calloc(count == 0u ? 1u : count, sizeof(uint32_t));
    if (para_offs == NULL) {
        return false;
    }

    ikb_span_t *spans = NULL;
    uint32_t span_count = 0u, span_cap = 0u;

    ikc_footnote_input_t *fns = NULL;
    uint16_t fn_count = 0u, fn_cap = 0u;

    ikc_image_input_t *imgs = NULL;
    const encoded_image_t **img_encs = NULL;
    uint16_t img_count = 0u, img_cap = 0u;

    bool ok = true;

    /* 1. Concatenate paragraph texts with single '\n' and collect inline spans, footnotes, images, anchors */
    for (size_t i = 0u; ok && i < count; i++) {
        if (i > 0u && !sb_append_ch(&text_sb, '\n')) {
            ok = false;
            break;
        }
        if (text_sb.len > (size_t)UINT32_MAX - paras[i].text.len) {
            ok = false;
            break;
        }
        uint32_t poff = (uint32_t)text_sb.len;
        para_offs[i] = poff;

        if (paras[i].text.len > 0u && !sb_append(&text_sb, paras[i].text.data, paras[i].text.len)) {
            ok = false;
            break;
        }

        if (paras[i].kind == PARA_HR) {
            if (!push_span_dyn(&spans, &span_count, &span_cap, poff, 0u, IKB_SPAN_HR, 0u)) {
                ok = false;
                break;
            }
        } else if (paras[i].kind == PARA_TEXT && paras[i].heading_level > 0u && paras[i].text.len > 0u) {
            if (!push_span_dyn(&spans, &span_count, &span_cap,
                               poff, (uint32_t)paras[i].text.len,
                               IKB_SPAN_HEADING, paras[i].heading_level)) {
                ok = false;
                break;
            }
        }

        /* Inline spans (already strictly within single paragraph -> zero '\n' crossing) */
        for (size_t s = 0u; s < paras[i].inl_count; s++) {
            const para_inl_span_t *isp = &paras[i].inl_spans[s];
            if (isp->len > 0u && isp->rel_off + isp->len <= (uint32_t)paras[i].text.len) {
                if (!push_span_dyn(&spans, &span_count, &span_cap,
                                   poff + isp->rel_off, isp->len, isp->kind, 0u)) {
                    ok = false;
                    break;
                }
            }
        }

        /* Footnotes */
        for (size_t f = 0u; f < paras[i].fn_count; f++) {
            if (fn_count == 65535u) break;
            if (fn_count == fn_cap) {
                uint16_t ncap = (fn_cap == 0u) ? 8u : (fn_cap > 32767u ? 65535u : (uint16_t)(fn_cap * 2u));
                ikc_footnote_input_t *nf = (ikc_footnote_input_t *)realloc(fns, (size_t)ncap * sizeof(ikc_footnote_input_t));
                if (nf == NULL) { ok = false; break; }
                fns    = nf;
                fn_cap = ncap;
            }
            fns[fn_count].text_offset = poff + paras[i].fns[f].rel_off;
            fns[fn_count].text        = paras[i].fns[f].text;
            fns[fn_count].text_len    = paras[i].fns[f].text_len;
            fns[fn_count].flags       = 0u;
            fn_count++;
        }

        /* Images */
        for (size_t m = 0u; m < paras[i].img_count; m++) {
            if (img_count == 65535u) { ok = false; break; }
            if (img_count == img_cap) {
                uint16_t ncap = (img_cap == 0u) ? 8u : (img_cap > 32767u ? 65535u : (uint16_t)(img_cap * 2u));
                ikc_image_input_t *ni = (ikc_image_input_t *)realloc(imgs, (size_t)ncap * sizeof(ikc_image_input_t));
                const encoded_image_t **ne = (const encoded_image_t **)realloc(img_encs, (size_t)ncap * sizeof(encoded_image_t *));
                if (ni == NULL || ne == NULL) {
                    free(ni);
                    free(ne);
                    ok = false;
                    break;
                }
                imgs     = ni;
                img_encs = ne;
                img_cap  = ncap;
            }
            const encoded_image_t *enc = paras[i].imgs[m].enc;
            ikc_image_input_t *im = &imgs[img_count];
            memset(im, 0, sizeof(*im));
            im->text_offset = poff + paras[i].imgs[m].rel_off;
            im->orig_w      = enc->orig_w;
            im->orig_h      = enc->orig_h;
            im->enc_w       = enc->enc_w;
            im->enc_h       = enc->enc_h;
            im->stride      = enc->stride;
            im->pixel_fmt   = enc->pixel_fmt;
            im->codec       = enc->codec;
            im->flags       = enc->flags;
            im->alt         = paras[i].imgs[m].alt;
            im->alt_len     = paras[i].imgs[m].alt_len;
            im->raw_size    = enc->raw_size;
            img_encs[img_count] = enc;
            img_count++;
        }

        /* Intra-chapter anchors */
        for (size_t a = 0u; a < paras[i].anchor_count; a++) {
            if (!anchor_map_add(anchors, xhtml_path, paras[i].anchors[a].id,
                                chapter_index, poff + paras[i].anchors[a].rel_off)) {
                ok = false;
                break;
            }
        }
    }

    /* 2. Emit merged multi-paragraph CODE_BLOCK spans */
    for (size_t i = 0u; ok && i < count; ) {
        if (paras[i].kind != PARA_CODE || paras[i].pre_id == 0u) {
            i++;
            continue;
        }
        uint32_t pid = paras[i].pre_id;
        size_t j = i + 1u;
        while (j < count && paras[j].kind == PARA_CODE && paras[j].pre_id == pid) {
            j++;
        }
        uint32_t start_off = para_offs[i];
        uint32_t end_off   = para_offs[j - 1u] + (uint32_t)paras[j - 1u].text.len;
        if (end_off > start_off) {
            ok = push_span_dyn(&spans, &span_count, &span_cap, start_off, end_off - start_off, IKB_SPAN_CODE_BLOCK, 0u);
        }
        i = j;
    }

    /* 3. Emit properly nested QUOTE(arg = 1..d) spans */
    for (uint8_t d = 1u; ok && d <= EPUB2IKB_MAX_QUOTE_TRACK; d++) {
        size_t i = 0u;
        while (i < count) {
            if (paras[i].quote_depth < d) {
                i++;
                continue;
            }
            uint32_t qid = paras[i].quote_ids[d - 1u];
            size_t j = i + 1u;
            while (j < count && paras[j].quote_depth >= d && paras[j].quote_ids[d - 1u] == qid) {
                j++;
            }
            uint32_t start_off = para_offs[i];
            uint32_t end_off   = para_offs[j - 1u] + (uint32_t)paras[j - 1u].text.len;
            if (end_off > start_off) {
                ok = push_span_dyn(&spans, &span_count, &span_cap, start_off, end_off - start_off, IKB_SPAN_QUOTE, d);
                if (!ok) break;
            }
            i = j;
        }
    }

    /* 4. Emit ALIGN spans */
    for (size_t i = 0u; ok && i < count; ) {
        if (paras[i].align == 0u || paras[i].kind == PARA_HR) {
            i++;
            continue;
        }
        uint8_t aln  = paras[i].align;
        uint32_t aid = paras[i].align_id;
        size_t j = i + 1u;
        while (j < count && paras[j].align == aln && paras[j].align_id == aid && paras[j].kind != PARA_HR) {
            j++;
        }
        uint32_t start_off = para_offs[i];
        uint32_t end_off   = para_offs[j - 1u] + (uint32_t)paras[j - 1u].text.len;
        if (end_off > start_off) {
            ok = push_span_dyn(&spans, &span_count, &span_cap, start_off, end_off - start_off, IKB_SPAN_ALIGN, aln);
        }
        i = j;
    }

    /* 5. Canonical sort & deduplicate Spans[] by (text_offset ASC, length DESC, kind ASC, arg ASC) */
    if (ok && span_count > 1u) {
        qsort(spans, (size_t)span_count, sizeof(ikb_span_t), cmp_ikb_spans);
        uint32_t w = 1u;
        for (uint32_t i = 1u; i < span_count; i++) {
            if (cmp_ikb_spans(&spans[w - 1u], &spans[i]) != 0) {
                spans[w++] = spans[i];
            }
        }
        span_count = w;
    }

    /* 6. Write IKC1 block into in-memory growable IO */
    if (ok) {
        ikb_io_t ch_io;
        ikb_grow_io_init(&out_ch->ikc_buf, false, &ch_io);

        ikc_build_meta_t cmeta;
        memset(&cmeta, 0, sizeof(cmeta));
        cmeta.chapter_uid    = chapter_index;
        cmeta.flags          = 0u;
        cmeta.text_codec     = raw_text ? (uint8_t)IKB_CODEC_RAW : (uint8_t)IKB_CODEC_LZ4_RAW;
        cmeta.compute_utf16  = true;
        cmeta.text           = (text_sb.len > 0u) ? text_sb.data : "";
        cmeta.text_size      = (uint32_t)text_sb.len;
        cmeta.spans          = spans;
        cmeta.span_count     = span_count;
        cmeta.footnotes      = fns;
        cmeta.footnote_count = fn_count;
        cmeta.images         = imgs;
        cmeta.image_count    = img_count;

        ch_blob_emit_ctx_t bctx;
        bctx.blobs = img_encs;
        bctx.count = img_count;

        ikc_header_t ch_hdr;
        ikb_err_t err = ikc_write(&ch_io, &cmeta,
                                  (img_count > 0u) ? emit_ch_image_blob_cb : NULL,
                                  &bctx, ikb_stdio_alloc_ptr(), &ch_hdr);
        if (err != IKB_OK) {
            ikb_grow_io_free(&out_ch->ikc_buf);
            fprintf(stderr, "error: ikc_write(chapter %u from '%s') failed: %s\n",
                    chapter_index, xhtml_path, ikb_err_str(err));
            ok = false;
        }
    }

    free(para_offs);
    free(spans);
    free(fns);
    free(imgs);
    free(img_encs);
    sb_free(&text_sb);
    return ok;
}

static bool split_and_serialize_ir_doc(const ir_doc_t *doc, const char *xhtml_path,
                                       uint32_t max_chapter_bytes, bool raw_text,
                                       anchor_map_t *anchors,
                                       built_ch_t **inout_chs, uint32_t *inout_ch_count, uint32_t *inout_ch_cap) {
    /* Record spine start anchor (xhtml_path, "") -> (first_chapter_index, 0) */
    if (!anchor_map_add(anchors, xhtml_path, "", *inout_ch_count, 0u)) {
        return false;
    }

    size_t start = 0u;
    while (start < doc->count) {
        /* Skip leading empty PARA_CODE lines at split start so CODE_BLOCK never starts empty */
        while (start < doc->count && doc->paras[start].kind == PARA_CODE && doc->paras[start].text.len == 0u
               && doc->paras[start].anchor_count == 0u && doc->paras[start].fn_count == 0u) {
            start++;
        }
        if (start >= doc->count) {
            break;
        }

        size_t end = start + 1u;
        /* Never leave a split slice consisting ONLY of PARA_HR (must include at least 1 non-HR paragraph!) */
        while (end < doc->count && doc->paras[end - 1u].kind == PARA_HR) {
            end++;
        }

        uint64_t acc_bytes = 0ull;
        for (size_t i = start; i < end; i++) {
            if (i > start) acc_bytes += 1ull;
            acc_bytes += (uint64_t)doc->paras[i].text.len;
        }

        while (end < doc->count) {
            uint64_t next_bytes = acc_bytes + 1ull + (uint64_t)doc->paras[end].text.len;
            if (max_chapter_bytes > 0u && next_bytes > (uint64_t)max_chapter_bytes) {
                break;
            }
            acc_bytes = next_bytes;
            end++;
        }

        /* Back up split boundary if slice ends on PARA_HR, an empty PARA_CODE line,
         * or a trailing orphan HEADING paragraph whose body was pushed to the next split chapter */
        size_t slice_end = end;
        while (slice_end > start + 1u
               && (doc->paras[slice_end - 1u].kind == PARA_HR
                   || (doc->paras[slice_end - 1u].kind == PARA_CODE && doc->paras[slice_end - 1u].text.len == 0u)
                   || (slice_end < doc->count && doc->paras[slice_end - 1u].heading_level > 0u))) {
            slice_end--;
        }

        if (*inout_ch_count == *inout_ch_cap) {
            uint32_t ncap = (*inout_ch_cap == 0u) ? 32u : (*inout_ch_cap) * 2u;
            built_ch_t *nc = (built_ch_t *)realloc(*inout_chs, (size_t)ncap * sizeof(built_ch_t));
            if (nc == NULL) return false;
            *inout_chs    = nc;
            *inout_ch_cap = ncap;
        }

        if (!serialize_ir_slice_to_ikc(
                doc->paras + start, slice_end - start,
                xhtml_path, *inout_ch_count, raw_text,
                anchors, &(*inout_chs)[*inout_ch_count])) {
            return false;
        }
        (*inout_ch_count)++;
        start = slice_end;
    }

    return true;
}

/* -------------------------------------------------------------------------
 * EPUB 3 nav.xhtml & EPUB 2 toc.ncx Parsers
 * ------------------------------------------------------------------------- */
typedef struct {
    char   *title;
    char   *target_zip_path;
    char   *frag_id;
    uint8_t raw_level;
} raw_toc_item_t;

typedef struct {
    raw_toc_item_t *items;
    size_t          count;
    size_t          cap;
} raw_toc_list_t;

static void raw_toc_list_free(raw_toc_list_t *l) {
    for (size_t i = 0u; i < l->count; i++) {
        free(l->items[i].title);
        free(l->items[i].target_zip_path);
        free(l->items[i].frag_id);
    }
    free(l->items);
    memset(l, 0, sizeof(*l));
}

static bool raw_toc_push(raw_toc_list_t *l, const char *title,
                         const char *zip_path, const char *frag_id, uint8_t level) {
    if (title == NULL || title[0] == '\0' || zip_path == NULL || zip_path[0] == '\0') {
        return true;
    }
    if (l->count == l->cap) {
        size_t ncap = (l->cap == 0u) ? 32u : l->cap * 2u;
        raw_toc_item_t *ni = (raw_toc_item_t *)realloc(l->items, ncap * sizeof(raw_toc_item_t));
        if (ni == NULL) return false;
        l->items = ni;
        l->cap   = ncap;
    }
    raw_toc_item_t *it = &l->items[l->count];
    it->title           = dup_cstr(title);
    it->target_zip_path = dup_cstr(zip_path);
    it->frag_id         = dup_cstr(frag_id != NULL ? frag_id : "");
    it->raw_level       = level;
    if (it->title == NULL || it->target_zip_path == NULL || it->frag_id == NULL) {
        free(it->title);
        free(it->target_zip_path);
        free(it->frag_id);
        return false;
    }
    l->count++;
    return true;
}

/* Parse EPUB 3 Navigation Document (<nav epub:type="toc"> nested <ol>/<li>/<a>) */
static bool parse_nav_xhtml_toc(mz_zip_archive *zip, const char *nav_zip_path,
                                bool require_toc_type, raw_toc_list_t *out_toc) {
    size_t xml_len = 0u;
    uint8_t *xml = epub_extract_entry(zip, nav_zip_path, &xml_len);
    if (xml == NULL) {
        return false;
    }

    xml_lexer_t xl;
    xml_lexer_init(&xl, xml, xml_len);
    xml_tok_t tok;

    bool in_toc_nav = false;
    int nav_depth   = 0;
    int list_depth  = 0;
    bool in_a       = false;

    str_buf_t scratch, href_sb, a_raw, clean_title, tpath_sb, frag_sb;
    memset(&scratch, 0, sizeof(scratch));
    memset(&href_sb, 0, sizeof(href_sb));
    memset(&a_raw, 0, sizeof(a_raw));
    memset(&clean_title, 0, sizeof(clean_title));
    memset(&tpath_sb, 0, sizeof(tpath_sb));
    memset(&frag_sb, 0, sizeof(frag_sb));

    uint8_t cur_a_lvl = 0u;
    bool ok = true;

    while (ok && xml_next_tok(&xl, &tok) != XML_TOK_EOF) {
        if (tok.kind == XML_TOK_TAG_OPEN) {
            bool is_void = tok.self_closing || is_html_void_tag(tok.ptr, tok.len);
            if (!is_void
                && (local_name_eq_ci(tok.ptr, tok.len, "script") || local_name_eq_ci(tok.ptr, tok.len, "style"))) {
                xml_skip_raw_element(&xl, tok.ptr, tok.len);
                continue;
            }

            if (!in_toc_nav) {
                if (!is_void && local_name_eq_ci(tok.ptr, tok.len, "nav")) {
                    bool is_toc = !require_toc_type
                               || (xml_get_attr(&tok, "epub:type", false, &scratch)
                                   && token_list_has_ci(scratch.data, "toc"))
                               || (xml_get_attr(&tok, "type", true, &scratch)
                                   && token_list_has_ci(scratch.data, "toc"))
                               || (xml_get_attr(&tok, "role", false, &scratch)
                                   && token_list_has_ci(scratch.data, "doc-toc"));
                    if (is_toc) {
                        in_toc_nav = true;
                        nav_depth  = 1;
                        list_depth = 0;
                    }
                }
                continue;
            }

            if (!is_void && local_name_eq_ci(tok.ptr, tok.len, "nav")) {
                nav_depth++;
            } else if (!is_void && (local_name_eq_ci(tok.ptr, tok.len, "ol") || local_name_eq_ci(tok.ptr, tok.len, "ul"))) {
                list_depth++;
            } else if (!is_void && !in_a && local_name_eq_ci(tok.ptr, tok.len, "a")) {
                if (xml_get_attr(&tok, "href", false, &href_sb)
                    && resolve_href_and_frag(nav_zip_path, href_sb.data, &tpath_sb, &frag_sb)) {
                    in_a = true;
                    sb_clear(&a_raw);
                    cur_a_lvl = (list_depth > 1) ? (uint8_t)((list_depth - 1 > 250) ? 250 : (list_depth - 1)) : 0u;
                }
            }
        } else if (tok.kind == XML_TOK_TEXT) {
            if (in_toc_nav && in_a) {
                if (tok.is_cdata) {
                    ok = sb_append(&a_raw, tok.ptr, tok.len);
                } else {
                    ok = decode_entities_to_sb(tok.ptr, tok.len, &a_raw);
                }
            }
        } else if (tok.kind == XML_TOK_TAG_CLOSE) {
            if (!in_toc_nav || is_html_void_tag(tok.ptr, tok.len)) {
                continue;
            }
            if (in_a && local_name_eq_ci(tok.ptr, tok.len, "a")) {
                in_a = false;
                if (clean_single_line_utf8(a_raw.data != NULL ? a_raw.data : "", a_raw.len, false, &clean_title)
                    && clean_title.len > 0u) {
                    ok = raw_toc_push(out_toc, clean_title.data, tpath_sb.data, frag_sb.data, cur_a_lvl);
                }
            } else if (local_name_eq_ci(tok.ptr, tok.len, "ol") || local_name_eq_ci(tok.ptr, tok.len, "ul")) {
                if (list_depth > 0) list_depth--;
            } else if (local_name_eq_ci(tok.ptr, tok.len, "nav")) {
                nav_depth--;
                if (nav_depth <= 0) {
                    break;
                }
            }
        }
    }

    sb_free(&scratch);
    sb_free(&href_sb);
    sb_free(&a_raw);
    sb_free(&clean_title);
    sb_free(&tpath_sb);
    sb_free(&frag_sb);
    free(xml);
    return ok && out_toc->count > 0u;
}

typedef struct {
    char   *title;
    char   *zip_path;
    char   *frag_id;
    uint8_t level;
    bool    emitted;
} ncx_frame_t;

/* Parse EPUB 2 NCX (<navMap> nested <navPoint>) */
static bool parse_toc_ncx(mz_zip_archive *zip, const char *ncx_zip_path, raw_toc_list_t *out_toc) {
    size_t xml_len = 0u;
    uint8_t *xml = epub_extract_entry(zip, ncx_zip_path, &xml_len);
    if (xml == NULL) {
        return false;
    }

    xml_lexer_t xl;
    xml_lexer_init(&xl, xml, xml_len);
    xml_tok_t tok;

    ncx_frame_t stack[64];
    size_t sp = 0u;
    bool in_navmap   = false;
    bool in_navlabel = false;
    bool in_text     = false;

    str_buf_t txt_raw, clean_title, src_sb, tpath_sb, frag_sb;
    memset(&txt_raw, 0, sizeof(txt_raw));
    memset(&clean_title, 0, sizeof(clean_title));
    memset(&src_sb, 0, sizeof(src_sb));
    memset(&tpath_sb, 0, sizeof(tpath_sb));
    memset(&frag_sb, 0, sizeof(frag_sb));

    bool ok = true;

    while (ok && xml_next_tok(&xl, &tok) != XML_TOK_EOF) {
        if (tok.kind == XML_TOK_TAG_OPEN) {
            if (local_name_eq_ci(tok.ptr, tok.len, "navMap")) {
                in_navmap = !tok.self_closing;
            } else if (in_navmap && local_name_eq_ci(tok.ptr, tok.len, "navPoint")) {
                /* Before pushing a child <navPoint>, emit parent <navPoint> so reading order is preserved! */
                if (sp > 0u && !stack[sp - 1u].emitted
                    && stack[sp - 1u].title != NULL && stack[sp - 1u].zip_path != NULL) {
                    ok = raw_toc_push(out_toc, stack[sp - 1u].title, stack[sp - 1u].zip_path,
                                      stack[sp - 1u].frag_id, stack[sp - 1u].level);
                    stack[sp - 1u].emitted = true;
                }
                if (!tok.self_closing && sp < 64u) {
                    memset(&stack[sp], 0, sizeof(ncx_frame_t));
                    stack[sp].level = (uint8_t)sp;
                    sp++;
                }
            } else if (sp > 0u && local_name_eq_ci(tok.ptr, tok.len, "navLabel")) {
                in_navlabel = !tok.self_closing;
            } else if (in_navlabel && local_name_eq_ci(tok.ptr, tok.len, "text")) {
                in_text = !tok.self_closing;
                sb_clear(&txt_raw);
            } else if (sp > 0u && local_name_eq_ci(tok.ptr, tok.len, "content")) {
                if (stack[sp - 1u].zip_path == NULL
                    && xml_get_attr(&tok, "src", false, &src_sb)
                    && resolve_href_and_frag(ncx_zip_path, src_sb.data, &tpath_sb, &frag_sb)) {
                    stack[sp - 1u].zip_path = dup_cstr(tpath_sb.data);
                    stack[sp - 1u].frag_id  = dup_cstr(frag_sb.data);
                    if (!stack[sp - 1u].emitted && stack[sp - 1u].title != NULL && stack[sp - 1u].zip_path != NULL) {
                        ok = raw_toc_push(out_toc, stack[sp - 1u].title, stack[sp - 1u].zip_path,
                                          stack[sp - 1u].frag_id, stack[sp - 1u].level);
                        stack[sp - 1u].emitted = true;
                    }
                }
            }
        } else if (tok.kind == XML_TOK_TEXT) {
            if (in_text) {
                if (tok.is_cdata) {
                    ok = sb_append(&txt_raw, tok.ptr, tok.len);
                } else {
                    ok = decode_entities_to_sb(tok.ptr, tok.len, &txt_raw);
                }
            }
        } else if (tok.kind == XML_TOK_TAG_CLOSE) {
            if (local_name_eq_ci(tok.ptr, tok.len, "text")) {
                if (in_text && sp > 0u && stack[sp - 1u].title == NULL) {
                    if (clean_single_line_utf8(txt_raw.data != NULL ? txt_raw.data : "", txt_raw.len, false, &clean_title)
                        && clean_title.len > 0u) {
                        stack[sp - 1u].title = dup_cstr(clean_title.data);
                    }
                }
                in_text = false;
            } else if (local_name_eq_ci(tok.ptr, tok.len, "navLabel")) {
                in_navlabel = false;
            } else if (local_name_eq_ci(tok.ptr, tok.len, "navPoint")) {
                if (sp > 0u) {
                    sp--;
                    if (!stack[sp].emitted && stack[sp].title != NULL && stack[sp].zip_path != NULL) {
                        ok = raw_toc_push(out_toc, stack[sp].title, stack[sp].zip_path,
                                          stack[sp].frag_id, stack[sp].level);
                    }
                    free(stack[sp].title);
                    free(stack[sp].zip_path);
                    free(stack[sp].frag_id);
                }
            } else if (local_name_eq_ci(tok.ptr, tok.len, "navMap")) {
                in_navmap = false;
            }
        }
    }

    while (sp > 0u) {
        sp--;
        free(stack[sp].title);
        free(stack[sp].zip_path);
        free(stack[sp].frag_id);
    }

    sb_free(&txt_raw);
    sb_free(&clean_title);
    sb_free(&src_sb);
    sb_free(&tpath_sb);
    sb_free(&frag_sb);
    free(xml);
    return ok && out_toc->count > 0u;
}

static void normalize_toc_levels(ikb_toc_input_t *tocs, uint32_t toc_count) {
    if (toc_count == 0u) {
        return;
    }
    uint8_t min_lvl = tocs[0].level;
    for (uint32_t i = 1u; i < toc_count; i++) {
        if (tocs[i].level < min_lvl) {
            min_lvl = tocs[i].level;
        }
    }
    if (min_lvl > 0u) {
        for (uint32_t i = 0u; i < toc_count; i++) {
            tocs[i].level = (uint8_t)(tocs[i].level - min_lvl);
        }
    }
    tocs[0].level = 0u;
    for (uint32_t i = 1u; i < toc_count; i++) {
        if (tocs[i].level > (uint8_t)(tocs[i - 1u].level + 1u)) {
            tocs[i].level = (uint8_t)(tocs[i - 1u].level + 1u);
        }
    }
}

/* -------------------------------------------------------------------------
 * CLI Helpers & Main Entry
 * ------------------------------------------------------------------------- */
static bool parse_u32_str(const char *s, uint32_t *out) {
    if (s == NULL || *s == '\0') return false;
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v > 0xFFFFFFFFul) return false;
    *out = (uint32_t)v;
    return true;
}

static bool parse_u64_str(const char *s, uint64_t *out) {
    if (s == NULL || *s == '\0') return false;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') return false;
    *out = (uint64_t)v;
    return true;
}

static bool append_meta_str_grow(uint8_t **buf, size_t *cap, size_t *len,
                                 uint16_t tag, const char *val) {
    size_t vlen = strlen(val);
    if (vlen > 65535u) {
        vlen = utf8_safe_prefix_len(val, vlen, 65535u);
    }
    size_t need = *len + 4u + vlen;
    if (need > *cap) {
        size_t ncap = (*cap == 0u) ? 4096u : *cap * 2u;
        while (ncap < need) ncap *= 2u;
        uint8_t *nb = (uint8_t *)realloc(*buf, ncap);
        if (nb == NULL) return false;
        *buf = nb;
        *cap = ncap;
    }
    return ikb_meta_append_str(*buf, *cap, len, tag, val, vlen) == IKB_OK;
}

static bool append_meta_u64_grow(uint8_t **buf, size_t *cap, size_t *len,
                                 uint16_t tag, uint64_t val) {
    size_t need = *len + 12u;
    if (need > *cap) {
        size_t ncap = (*cap == 0u) ? 4096u : *cap * 2u;
        uint8_t *nb = (uint8_t *)realloc(*buf, ncap);
        if (nb == NULL) return false;
        *buf = nb;
        *cap = ncap;
    }
    return ikb_meta_append_u64(*buf, *cap, len, tag, val) == IKB_OK;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s <input.epub> -o <output.ikb> [options]\n"
        "Options:\n"
        "  -o, --out <output.ikb>          Output .ikb path\n"
        "  --title <TITLE>                 Override OPF dc:title\n"
        "  --author <AUTHOR>               Override OPF dc:creator (repeatable)\n"
        "  --image-width <PX>              Max block/cover image width (default %u)\n"
        "  --image-fmt <i4|i2|i1|l8|passthrough>  Image pixel format (default i4)\n"
        "  --dither <none|bayer|fs>        Dithering mode (default none)\n"
        "  --max-chapter-bytes <BYTES>     Split oversize chapters on paragraph boundaries (default %u, 0=disable)\n"
        "  --raw-text                      Store chapter text uncompressed (IKB_CODEC_RAW)\n"
        "  --no-images                     Omit cover and image blobs (IKB_PIX_NONE preserving orig_w/orig_h & alt)\n"
        "  --timestamp <UNIX_SEC>          Write CREATED_AT timestamp (overridden by SOURCE_DATE_EPOCH)\n",
        prog, EPUB2IKB_DEFAULT_IMAGE_WIDTH, EPUB2IKB_DEFAULT_MAX_CH_BYTES);
}

typedef struct {
    char  *zip_path;
    char **trail_anchors;
    size_t trail_count;
} skipped_spine_t;

int main(int argc, char **argv) {
    const char *input_path   = NULL;
    const char *output_path  = NULL;
    const char *cli_title    = NULL;
    const char **cli_authors = (const char **)calloc((size_t)argc + 1u, sizeof(const char *));
    size_t cli_author_count  = 0u;

    img_encode_opts_t img_opts;
    img_opts.no_images   = false;
    img_opts.passthrough = false;
    img_opts.target_fmt  = IKB_PIX_I4;
    img_opts.dither      = IKB_DITHER_NONE;
    img_opts.max_width   = EPUB2IKB_DEFAULT_IMAGE_WIDTH;

    uint32_t max_chapter_bytes = EPUB2IKB_DEFAULT_MAX_CH_BYTES;
    bool raw_text              = false;
    bool has_ts_arg            = false;
    uint64_t ts_arg            = 0ull;

    if (cli_authors == NULL) {
        return 1;
    }

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if ((strcmp(a, "-o") == 0 || strcmp(a, "--out") == 0) && i + 1 < argc) {
            output_path = argv[++i];
        } else if (strcmp(a, "--title") == 0 && i + 1 < argc) {
            cli_title = argv[++i];
        } else if (strcmp(a, "--author") == 0 && i + 1 < argc) {
            cli_authors[cli_author_count++] = argv[++i];
        } else if (strcmp(a, "--image-width") == 0 && i + 1 < argc) {
            if (!parse_u32_str(argv[++i], &img_opts.max_width)) {
                fprintf(stderr, "error: invalid --image-width\n");
                free(cli_authors);
                return 2;
            }
        } else if (strcmp(a, "--image-fmt") == 0 && i + 1 < argc) {
            const char *f = argv[++i];
            if (strcmp(f, "i4") == 0)               { img_opts.target_fmt = IKB_PIX_I4; img_opts.passthrough = false; }
            else if (strcmp(f, "i2") == 0)          { img_opts.target_fmt = IKB_PIX_I2; img_opts.passthrough = false; }
            else if (strcmp(f, "i1") == 0)          { img_opts.target_fmt = IKB_PIX_I1; img_opts.passthrough = false; }
            else if (strcmp(f, "l8") == 0)          { img_opts.target_fmt = IKB_PIX_L8; img_opts.passthrough = false; }
            else if (strcmp(f, "passthrough") == 0) { img_opts.passthrough = true; }
            else {
                fprintf(stderr, "error: invalid --image-fmt '%s' (expected i4|i2|i1|l8|passthrough)\n", f);
                free(cli_authors);
                return 2;
            }
        } else if (strcmp(a, "--dither") == 0 && i + 1 < argc) {
            const char *d = argv[++i];
            if (strcmp(d, "none") == 0)       img_opts.dither = IKB_DITHER_NONE;
            else if (strcmp(d, "bayer") == 0) img_opts.dither = IKB_DITHER_BAYER4;
            else if (strcmp(d, "fs") == 0)    img_opts.dither = IKB_DITHER_FS;
            else {
                fprintf(stderr, "error: invalid --dither '%s' (expected none|bayer|fs)\n", d);
                free(cli_authors);
                return 2;
            }
        } else if (strcmp(a, "--max-chapter-bytes") == 0 && i + 1 < argc) {
            if (!parse_u32_str(argv[++i], &max_chapter_bytes)) {
                fprintf(stderr, "error: invalid --max-chapter-bytes\n");
                free(cli_authors);
                return 2;
            }
        } else if (strcmp(a, "--raw-text") == 0) {
            raw_text = true;
        } else if (strcmp(a, "--no-images") == 0) {
            img_opts.no_images = true;
        } else if (strcmp(a, "--timestamp") == 0 && i + 1 < argc) {
            if (!parse_u64_str(argv[++i], &ts_arg)) {
                fprintf(stderr, "error: invalid --timestamp\n");
                free(cli_authors);
                return 2;
            }
            has_ts_arg = true;
        } else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            print_usage(argv[0]);
            free(cli_authors);
            return 0;
        } else if (a[0] == '-') {
            fprintf(stderr, "error: unknown or incomplete option '%s'\n", a);
            print_usage(argv[0]);
            free(cli_authors);
            return 2;
        } else if (input_path == NULL) {
            input_path = a;
        } else {
            fprintf(stderr, "error: unexpected positional argument '%s'\n", a);
            print_usage(argv[0]);
            free(cli_authors);
            return 2;
        }
    }

    if (input_path == NULL || output_path == NULL) {
        print_usage(argv[0]);
        free(cli_authors);
        return 2;
    }

    int rc = 1;
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    bool zip_open = false;

    str_buf_t opf_path_sb;
    memset(&opf_path_sb, 0, sizeof(opf_path_sb));

    opf_package_t pkg;
    memset(&pkg, 0, sizeof(pkg));

    fn_dict_t fn_dict;
    memset(&fn_dict, 0, sizeof(fn_dict));

    img_cache_t img_cache;
    memset(&img_cache, 0, sizeof(img_cache));

    encoded_image_t cover_enc;
    memset(&cover_enc, 0, sizeof(cover_enc));
    bool have_cover = false;

    anchor_map_t anchors;
    memset(&anchors, 0, sizeof(anchors));

    built_ch_t *built_chs = NULL;
    uint32_t built_count  = 0u;
    uint32_t built_cap    = 0u;

    raw_toc_list_t raw_toc;
    memset(&raw_toc, 0, sizeof(raw_toc));

    ikb_toc_input_t *tocs = NULL;
    uint32_t toc_count    = 0u;

    uint8_t *meta_buf = NULL;
    size_t meta_cap   = 0u;
    size_t meta_len   = 0u;

    skipped_spine_t *skipped_spines = NULL;
    size_t skipped_count = 0u;

    /* 1. Open EPUB ZIP archive & parse META-INF/container.xml + OPF */
    if (!mz_zip_reader_init_file(&zip, input_path, 0u)) {
        fprintf(stderr, "error: cannot open EPUB ZIP archive '%s': %s\n",
                input_path, mz_zip_get_error_string(mz_zip_get_last_error(&zip)));
        goto cleanup;
    }
    zip_open = true;

    if (!parse_container_xml(&zip, &opf_path_sb)) {
        fprintf(stderr, "error: missing or invalid META-INF/container.xml in '%s'\n", input_path);
        goto cleanup;
    }
    if (!parse_opf_package(&zip, opf_path_sb.data, &pkg)) {
        fprintf(stderr, "error: failed to parse OPF package '%s' in '%s'\n", opf_path_sb.data, input_path);
        goto cleanup;
    }

    /* 2. Locate nav_item, ncx_item, and cover_item in OPF <manifest> */
    const opf_item_t *nav_item   = NULL;
    const opf_item_t *ncx_item   = NULL;
    const opf_item_t *cover_item = NULL;

    for (size_t i = 0u; i < pkg.item_count; i++) {
        const opf_item_t *it = &pkg.items[i];
        if (nav_item == NULL && token_list_has_ci(it->properties, "nav")) {
            nav_item = it;
        }
        if (cover_item == NULL && token_list_has_ci(it->properties, "cover-image")) {
            cover_item = it;
        }
        if (ncx_item == NULL && pkg.spine_toc_id != NULL && strcmp(it->id, pkg.spine_toc_id) == 0) {
            ncx_item = it;
        }
    }
    if (cover_item == NULL && pkg.cover_meta_id != NULL) {
        cover_item = opf_find_item_by_id(&pkg, pkg.cover_meta_id);
    }
    if (ncx_item == NULL) {
        for (size_t i = 0u; i < pkg.item_count; i++) {
            if (str_icontains(pkg.items[i].media_type, "dtbncx")) {
                ncx_item = &pkg.items[i];
                break;
            }
        }
    }

    /* 3. Build Metadata TLV section (§5.3) */
    const char *final_title = (cli_title != NULL) ? cli_title : pkg.title;
    if (final_title != NULL && final_title[0] != '\0') {
        if (!append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_TITLE, final_title)) {
            goto cleanup;
        }
    }
    if (cli_author_count > 0u) {
        for (size_t i = 0u; i < cli_author_count; i++) {
            if (!append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_AUTHOR, cli_authors[i])) {
                goto cleanup;
            }
        }
    } else {
        for (size_t i = 0u; i < pkg.author_count; i++) {
            if (pkg.authors[i] != NULL && pkg.authors[i][0] != '\0') {
                if (!append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_AUTHOR, pkg.authors[i])) {
                    goto cleanup;
                }
            }
        }
    }
    if (pkg.lang != NULL && pkg.lang[0] != '\0'
        && !append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_LANG, pkg.lang)) {
        goto cleanup;
    }
    if (pkg.book_id != NULL && pkg.book_id[0] != '\0'
        && !append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_BOOK_ID, pkg.book_id)) {
        goto cleanup;
    }
    if (pkg.publisher != NULL && pkg.publisher[0] != '\0'
        && !append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_PUBLISHER, pkg.publisher)) {
        goto cleanup;
    }
    if (pkg.description != NULL && pkg.description[0] != '\0'
        && !append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_DESCRIPTION, pkg.description)) {
        goto cleanup;
    }

    const char *sde = getenv("SOURCE_DATE_EPOCH");
    uint64_t final_ts = 0ull;
    bool emit_ts = false;
    if (sde != NULL && sde[0] != '\0') {
        if (!parse_u64_str(sde, &final_ts)) {
            fprintf(stderr, "error: invalid SOURCE_DATE_EPOCH='%s'\n", sde);
            goto cleanup;
        }
        emit_ts = true;
    } else if (has_ts_arg) {
        final_ts = ts_arg;
        emit_ts = true;
    }
    if (emit_ts && !append_meta_u64_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_CREATED_AT, final_ts)) {
        goto cleanup;
    }
    if (!append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_GENERATOR, EPUB2IKB_GENERATOR)) {
        goto cleanup;
    }

    /* 4. Encode Cover image (unless --no-images) */
    if (!img_opts.no_images && cover_item != NULL && str_icontains(cover_item->media_type, "image")) {
        have_cover = encode_single_image(&zip, cover_item->zip_path, false, true, &img_opts, &cover_enc);
    }

    /* 5. Two-pass Footnote Pre-Scan across spine & manifest XHTML documents */
    for (size_t s = 0u; s < pkg.spine_count; s++) {
        const opf_item_t *it = opf_find_item_by_id(&pkg, pkg.spine[s].idref);
        if (it != NULL) {
            prescan_noteref_links_in_file(&zip, it->zip_path, &fn_dict);
        }
    }
    for (size_t i = 0u; i < pkg.item_count; i++) {
        const opf_item_t *it = &pkg.items[i];
        if (str_icontains(it->media_type, "html") || str_icontains(it->media_type, "xml")) {
            if (it == ncx_item) continue;
            extract_footnote_defs_in_file(&zip, it->zip_path, &fn_dict);
        }
    }

    /* 6. Parse each <spine> XHTML item in reading order -> Paragraph IR -> split & serialize IKC1 */
    skipped_spines = (skipped_spine_t *)calloc(pkg.spine_count + 1u, sizeof(skipped_spine_t));
    if (skipped_spines == NULL) {
        goto cleanup;
    }

    for (size_t s = 0u; s < pkg.spine_count; s++) {
        const opf_item_t *it = opf_find_item_by_id(&pkg, pkg.spine[s].idref);
        if (it == NULL) {
            continue;
        }
        /* Skip linear="no" nav document so TOC isn't duplicated as a chapter */
        if (it == nav_item && pkg.spine[s].linear_no) {
            continue;
        }

        ir_doc_t doc;
        char **trail_anchors = NULL;
        size_t trail_count   = 0u;
        if (!parse_xhtml_spine_to_ir(&zip, it->zip_path, &fn_dict, &img_cache, &img_opts,
                                     &doc, &trail_anchors, &trail_count)) {
            goto cleanup;
        }

        if (doc.count == 0u) {
            /* Completely empty spine item: skip emitting chapter, bind its path/anchors to next chapter */
            skipped_spines[skipped_count].zip_path      = dup_cstr(it->zip_path);
            skipped_spines[skipped_count].trail_anchors = trail_anchors;
            skipped_spines[skipped_count].trail_count   = trail_count;
            skipped_count++;
            ir_doc_free(&doc);
            continue;
        }

        /* Bind any preceding skipped empty spine items to the start of this non-empty chapter */
        for (size_t k = 0u; k < skipped_count; k++) {
            (void)anchor_map_add(&anchors, skipped_spines[k].zip_path, "", built_count, 0u);
            for (size_t a = 0u; a < skipped_spines[k].trail_count; a++) {
                (void)anchor_map_add(&anchors, skipped_spines[k].zip_path,
                                     skipped_spines[k].trail_anchors[a], built_count, 0u);
                free(skipped_spines[k].trail_anchors[a]);
            }
            free(skipped_spines[k].trail_anchors);
            free(skipped_spines[k].zip_path);
        }
        skipped_count = 0u;

        bool ser_ok = split_and_serialize_ir_doc(
            &doc, it->zip_path, max_chapter_bytes, raw_text,
            &anchors, &built_chs, &built_count, &built_cap
        );
        for (size_t a = 0u; a < trail_count; a++) {
            free(trail_anchors[a]);
        }
        free(trail_anchors);
        ir_doc_free(&doc);
        if (!ser_ok) {
            goto cleanup;
        }
    }

    /* Guarantee >= 1 chapter if every spine item in the EPUB was empty (§5.2) */
    if (built_count == 0u) {
        built_chs = (built_ch_t *)calloc(1u, sizeof(built_ch_t));
        if (built_chs == NULL) goto cleanup;
        built_cap = 1u;
        ir_doc_t empty_doc;
        memset(&empty_doc, 0, sizeof(empty_doc));
        if (!serialize_ir_slice_to_ikc(NULL, 0u, "", 0u, raw_text, &anchors, &built_chs[0])) {
            goto cleanup;
        }
        built_count = 1u;
    }

    /* Bind any trailing skipped empty spine items to the last chapter */
    for (size_t k = 0u; k < skipped_count; k++) {
        (void)anchor_map_add(&anchors, skipped_spines[k].zip_path, "", built_count - 1u, 0u);
        for (size_t a = 0u; a < skipped_spines[k].trail_count; a++) {
            (void)anchor_map_add(&anchors, skipped_spines[k].zip_path,
                                 skipped_spines[k].trail_anchors[a], built_count - 1u, 0u);
            free(skipped_spines[k].trail_anchors[a]);
        }
        free(skipped_spines[k].trail_anchors);
        free(skipped_spines[k].zip_path);
    }
    skipped_count = 0u;

    /* 7. Parse TOC (EPUB 3 nav.xhtml priority -> fallback any <nav> in nav.xhtml -> EPUB 2 toc.ncx) */
    bool got_toc = false;
    if (nav_item != NULL) {
        got_toc = parse_nav_xhtml_toc(&zip, nav_item->zip_path, true, &raw_toc);
        if (!got_toc) {
            got_toc = parse_nav_xhtml_toc(&zip, nav_item->zip_path, false, &raw_toc);
        }
    }
    if (!got_toc && ncx_item != NULL) {
        (void)parse_toc_ncx(&zip, ncx_item->zip_path, &raw_toc);
    }

    if (raw_toc.count > 0u) {
        tocs = (ikb_toc_input_t *)calloc(raw_toc.count, sizeof(ikb_toc_input_t));
        if (tocs == NULL) goto cleanup;

        for (size_t i = 0u; i < raw_toc.count; i++) {
            const raw_toc_item_t *rt = &raw_toc.items[i];
            const anchor_entry_t *ae = NULL;
            if (rt->frag_id[0] != '\0') {
                ae = anchor_map_find(&anchors, rt->target_zip_path, rt->frag_id);
            }
            if (ae == NULL) {
                ae = anchor_map_find(&anchors, rt->target_zip_path, "");
            }
            if (ae == NULL) {
                continue; /* Unresolvable link pointing outside spine */
            }
            size_t tlen = utf8_safe_prefix_len(rt->title, strlen(rt->title), 4096u);
            if (tlen == 0u) continue;

            tocs[toc_count].chapter_index = ae->chapter_index;
            tocs[toc_count].text_offset   = ae->text_offset;
            tocs[toc_count].title         = rt->title;
            tocs[toc_count].title_len     = (uint16_t)tlen;
            tocs[toc_count].level         = rt->raw_level;
            tocs[toc_count].flags         = 0u;
            toc_count++;
        }
        normalize_toc_levels(tocs, toc_count);
    }

    /* 8. Stream-merge Cover, Metadata, TOC, and IKC1 chapters -> atomic publish (§5.7, §6.3) */
    ikb_cover_input_t cover_in;
    const ikb_cover_input_t *cover_ptr = NULL;
    if (have_cover && cover_enc.blob != NULL && cover_enc.blob_size > 0u) {
        memset(&cover_in, 0, sizeof(cover_in));
        cover_in.orig_w    = cover_enc.orig_w;
        cover_in.orig_h    = cover_enc.orig_h;
        cover_in.enc_w     = cover_enc.enc_w;
        cover_in.enc_h     = cover_enc.enc_h;
        cover_in.stride    = cover_enc.stride;
        cover_in.pixel_fmt = cover_enc.pixel_fmt;
        cover_in.codec     = cover_enc.codec;
        cover_in.flags     = (uint16_t)(cover_enc.flags & (IKB_IMG_FLAG_DITHERED | IKB_IMG_FLAG_TRANSPARENT_WHITE));
        cover_in.data      = cover_enc.blob;
        cover_in.data_size = cover_enc.blob_size;
        cover_ptr          = &cover_in;
    }

    ikb_atomic_file_t af;
    ikb_io_t dst_io;
    ikb_err_t err = ikb_atomic_begin(&af, output_path, &dst_io);
    if (err != IKB_OK) {
        fprintf(stderr, "error: cannot create '%s.tmp': %s\n", output_path, ikb_err_str(err));
        goto cleanup;
    }

    ikb_book_meta_buf_t mbuf;
    mbuf.data       = meta_buf;
    mbuf.size       = (uint32_t)meta_len;
    mbuf.book_flags = 0u;

    ikb_merger_t merger;
    err = ikb_merge_begin(
        &merger, &dst_io, &mbuf, cover_ptr,
        (toc_count > 0u) ? tocs : NULL, toc_count,
        built_count, ikb_stdio_alloc_ptr()
    );
    if (err != IKB_OK) {
        fprintf(stderr, "error: ikb_merge_begin failed: %s\n", ikb_err_str(err));
        ikb_atomic_abort(&af);
        goto cleanup;
    }

    for (uint32_t c = 0u; c < built_count; c++) {
        ikb_mem_io_t mio;
        ikb_io_t src_io;
        ikb_mem_io_init_ro(&mio, built_chs[c].ikc_buf.data, built_chs[c].ikc_buf.size, &src_io);
        err = ikb_merge_add_ikc(&merger, &src_io, true);
        if (err != IKB_OK) {
            fprintf(stderr, "error: ikb_merge_add_ikc(%u) failed: %s\n", c, ikb_err_str(err));
            ikb_merge_abort(&merger);
            ikb_atomic_abort(&af);
            goto cleanup;
        }
    }

    err = ikb_merge_finish(&merger);
    if (err != IKB_OK) {
        fprintf(stderr, "error: ikb_merge_finish failed: %s\n", ikb_err_str(err));
        ikb_atomic_abort(&af);
        goto cleanup;
    }

    err = ikb_atomic_commit(&af);
    if (err != IKB_OK) {
        fprintf(stderr, "error: atomic publish failed for '%s': %s\n", output_path, ikb_err_str(err));
        goto cleanup;
    }

    rc = 0;

cleanup:
    for (size_t k = 0u; k < skipped_count; k++) {
        for (size_t a = 0u; a < skipped_spines[k].trail_count; a++) {
            free(skipped_spines[k].trail_anchors[a]);
        }
        free(skipped_spines[k].trail_anchors);
        free(skipped_spines[k].zip_path);
    }
    free(skipped_spines);
    free(meta_buf);
    free(tocs);
    raw_toc_list_free(&raw_toc);
    for (uint32_t c = 0u; c < built_count; c++) {
        ikb_grow_io_free(&built_chs[c].ikc_buf);
    }
    free(built_chs);
    anchor_map_free(&anchors);
    free(cover_enc.zip_path);
    free(cover_enc.blob);
    img_cache_free(&img_cache);
    fn_dict_free(&fn_dict);
    opf_package_free(&pkg);
    sb_free(&opf_path_sb);
    if (zip_open) {
        (void)mz_zip_reader_end(&zip);
    }
    free(cli_authors);
    return rc;
}
