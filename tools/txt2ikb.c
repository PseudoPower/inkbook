#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef IKB_HAVE_ICONV
#include <iconv.h>
#endif

#include "ikb/ikb_book.h"
#include "ikb/ikb_chapter.h"
#include "ikb/ikb_codec.h"
#include "ikb_stdio.h"

#define TXT2IKB_GENERATOR             "txt2ikb/1.0"
#define TXT2IKB_DEFAULT_MAX_CH_BYTES  524288u
#define TXT2IKB_MAX_HEADING_BYTES     120u

/* -------------------------------------------------------------------------
 * Dynamic buffer & array helpers
 * ------------------------------------------------------------------------- */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} str_buf_t;

static bool sb_reserve(str_buf_t *sb, size_t extra) {
    if (extra > SIZE_MAX - sb->len) {
        return false;
    }
    size_t need = sb->len + extra;
    if (need <= sb->cap) {
        return true;
    }
    size_t ncap = (sb->cap == 0u) ? 256u : sb->cap;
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

static bool sb_append(str_buf_t *sb, const void *src, size_t n) {
    if (n == 0u) {
        return true;
    }
    if (!sb_reserve(sb, n)) {
        return false;
    }
    memcpy(sb->data + sb->len, src, n);
    sb->len += n;
    return true;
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
        return false;
    }
    return sb_append(sb, u, n);
}

static void sb_free(str_buf_t *sb) {
    free(sb->data);
    memset(sb, 0, sizeof(*sb));
}

/* -------------------------------------------------------------------------
 * Strict UTF-8 scalar decoder & normalization predicates (§3.1, §4.5)
 * ------------------------------------------------------------------------- */
static size_t utf8_decode_strict(const uint8_t *s, size_t len, uint32_t *out_cp) {
    if (len == 0u) {
        return 0u;
    }
    uint8_t b0 = s[0];
    if (b0 < 0x80u) {
        *out_cp = (uint32_t)b0;
        return 1u;
    }
    if (b0 < 0xC2u) {
        return 0u;
    }
    if (b0 < 0xE0u) {
        if (len < 2u || (s[1] & 0xC0u) != 0x80u) {
            return 0u;
        }
        *out_cp = (((uint32_t)b0 & 0x1Fu) << 6) | ((uint32_t)s[1] & 0x3Fu);
        return 2u;
    }
    if (b0 < 0xF0u) {
        if (len < 3u || (s[1] & 0xC0u) != 0x80u || (s[2] & 0xC0u) != 0x80u) {
            return 0u;
        }
        uint32_t cp = (((uint32_t)b0 & 0x0Fu) << 12)
                    | (((uint32_t)s[1] & 0x3Fu) << 6)
                    | ((uint32_t)s[2] & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return 0u;
        }
        *out_cp = cp;
        return 3u;
    }
    if (b0 <= 0xF4u) {
        if (len < 4u
            || (s[1] & 0xC0u) != 0x80u
            || (s[2] & 0xC0u) != 0x80u
            || (s[3] & 0xC0u) != 0x80u) {
            return 0u;
        }
        uint32_t cp = (((uint32_t)b0 & 0x07u) << 18)
                    | (((uint32_t)s[1] & 0x3Fu) << 12)
                    | (((uint32_t)s[2] & 0x3Fu) << 6)
                    | ((uint32_t)s[3] & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) {
            return 0u;
        }
        *out_cp = cp;
        return 4u;
    }
    return 0u;
}

static bool should_strip_non_display_cp(uint32_t cp) {
    /* Preserve U+00AD (soft hyphen), U+2028 (soft break), U+200D (ZWJ).
     * Strip source U+FFFC, BOM/ZWNBSP U+FEFF, and non-display zero-width format chars. */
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

static uint8_t *slurp_file(const char *path, size_t *out_size) {
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return NULL;
    }
    if (fseeko(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    off_t sz = ftello(fp);
    if (sz < 0 || fseeko(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz == 0u ? 1u : (size_t)sz);
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    if (sz > 0 && fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_size = (size_t)sz;
    return buf;
}

static bool is_strict_utf8_buf(const uint8_t *raw, size_t len) {
    size_t pos = 0u;
    if (len >= 3u && raw[0] == 0xEFu && raw[1] == 0xBBu && raw[2] == 0xBFu) {
        pos = 3u;
    }
    while (pos < len) {
        uint32_t cp = 0u;
        size_t adv = utf8_decode_strict(raw + pos, len - pos, &cp);
        if (adv == 0u) {
            return false;
        }
        pos += adv;
    }
    return true;
}

static bool decode_utf16_bom_to_utf8(const uint8_t *raw, size_t raw_len, bool little_endian,
                                     str_buf_t *out_utf8) {
    memset(out_utf8, 0, sizeof(*out_utf8));
    if ((raw_len & 1u) != 0u) {
        return false;
    }
    size_t pos = 0u;
    if (raw_len >= 2u
        && ((little_endian && raw[0] == 0xFFu && raw[1] == 0xFEu)
            || (!little_endian && raw[0] == 0xFEu && raw[1] == 0xFFu))) {
        pos = 2u;
    }

    while (pos + 1u < raw_len) {
        uint16_t u1 = little_endian
                    ? (uint16_t)((uint16_t)raw[pos] | ((uint16_t)raw[pos + 1u] << 8))
                    : (uint16_t)(((uint16_t)raw[pos] << 8) | (uint16_t)raw[pos + 1u]);
        pos += 2u;

        uint32_t cp = (uint32_t)u1;
        if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
            if (pos + 1u >= raw_len) {
                sb_free(out_utf8);
                return false;
            }
            uint16_t u2 = little_endian
                        ? (uint16_t)((uint16_t)raw[pos] | ((uint16_t)raw[pos + 1u] << 8))
                        : (uint16_t)(((uint16_t)raw[pos] << 8) | (uint16_t)raw[pos + 1u]);
            if (u2 < 0xDC00u || u2 > 0xDFFFu) {
                sb_free(out_utf8);
                return false;
            }
            pos += 2u;
            cp = 0x10000u + ((((uint32_t)u1 - 0xD800u) << 10) | ((uint32_t)u2 - 0xDC00u));
        } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
            sb_free(out_utf8);
            return false;
        }
        if (!sb_append_utf8_cp(out_utf8, cp)) {
            sb_free(out_utf8);
            return false;
        }
    }
    return true;
}

#ifdef IKB_HAVE_ICONV
static bool transcode_with_iconv_to_utf8(uint8_t *raw, size_t raw_len, const char *from_enc,
                                         str_buf_t *out_utf8) {
    memset(out_utf8, 0, sizeof(*out_utf8));
    iconv_t cd = iconv_open("UTF-8", from_enc);
    if (cd == (iconv_t)-1) {
        return false;
    }

    size_t cap = (raw_len > 64u) ? (raw_len * 2u + 64u) : 256u;
    char *dst = (char *)malloc(cap);
    if (dst == NULL) {
        (void)iconv_close(cd);
        return false;
    }

    char *in_p     = (char *)raw;
    size_t in_left = raw_len;
    size_t out_off = 0u;

    while (in_left > 0u) {
        char *out_p     = dst + out_off;
        size_t out_left = cap - out_off;
        size_t r = iconv(cd, &in_p, &in_left, &out_p, &out_left);
        out_off = (size_t)(out_p - dst);
        if (r != (size_t)-1) {
            break;
        }
        if (errno == E2BIG) {
            if (cap > SIZE_MAX / 2u) {
                free(dst);
                (void)iconv_close(cd);
                return false;
            }
            size_t ncap = cap * 2u;
            char *ndst = (char *)realloc(dst, ncap);
            if (ndst == NULL) {
                free(dst);
                (void)iconv_close(cd);
                return false;
            }
            dst = ndst;
            cap = ncap;
            continue;
        }
        free(dst);
        (void)iconv_close(cd);
        return false;
    }

    /* Flush any final shift state */
    for (;;) {
        char *out_p     = dst + out_off;
        size_t out_left = cap - out_off;
        size_t r = iconv(cd, NULL, NULL, &out_p, &out_left);
        out_off = (size_t)(out_p - dst);
        if (r != (size_t)-1) {
            break;
        }
        if (errno == E2BIG && cap <= SIZE_MAX / 2u) {
            size_t ncap = cap * 2u;
            char *ndst = (char *)realloc(dst, ncap);
            if (ndst == NULL) {
                free(dst);
                (void)iconv_close(cd);
                return false;
            }
            dst = ndst;
            cap = ncap;
            continue;
        }
        free(dst);
        (void)iconv_close(cd);
        return false;
    }

    (void)iconv_close(cd);
    out_utf8->data = dst;
    out_utf8->len  = out_off;
    out_utf8->cap  = cap;
    return true;
}
#endif

static bool decode_txt_encoding_to_utf8(uint8_t *raw, size_t raw_len, const char *enc_opt,
                                        const uint8_t **out_utf8_ptr, size_t *out_utf8_len,
                                        str_buf_t *owned_utf8) {
    memset(owned_utf8, 0, sizeof(*owned_utf8));
    bool is_auto = (enc_opt == NULL || strcmp(enc_opt, "auto") == 0);

    if (is_auto) {
        if (raw_len >= 2u && raw[0] == 0xFFu && raw[1] == 0xFEu) {
            if (decode_utf16_bom_to_utf8(raw, raw_len, true, owned_utf8)) {
                *out_utf8_ptr = (const uint8_t *)owned_utf8->data;
                *out_utf8_len = owned_utf8->len;
                return true;
            }
            fprintf(stderr, "error: invalid UTF-16LE sequence\n");
            return false;
        }
        if (raw_len >= 2u && raw[0] == 0xFEu && raw[1] == 0xFFu) {
            if (decode_utf16_bom_to_utf8(raw, raw_len, false, owned_utf8)) {
                *out_utf8_ptr = (const uint8_t *)owned_utf8->data;
                *out_utf8_len = owned_utf8->len;
                return true;
            }
            fprintf(stderr, "error: invalid UTF-16BE sequence\n");
            return false;
        }
        if (is_strict_utf8_buf(raw, raw_len)) {
            *out_utf8_ptr = raw;
            *out_utf8_len = raw_len;
            return true;
        }
#ifdef IKB_HAVE_ICONV
        if (transcode_with_iconv_to_utf8(raw, raw_len, "GB18030", owned_utf8)
            && is_strict_utf8_buf((const uint8_t *)owned_utf8->data, owned_utf8->len)) {
            *out_utf8_ptr = (const uint8_t *)owned_utf8->data;
            *out_utf8_len = owned_utf8->len;
            return true;
        }
        sb_free(owned_utf8);
        fprintf(stderr, "error: input is neither valid UTF-8/UTF-16 nor valid GB18030\n");
        return false;
#else
        *out_utf8_ptr = raw;
        *out_utf8_len = raw_len;
        return true;
#endif
    }

    if (strcmp(enc_opt, "utf8") == 0 || strcmp(enc_opt, "utf-8") == 0) {
        *out_utf8_ptr = raw;
        *out_utf8_len = raw_len;
        return true;
    }
    if (strcmp(enc_opt, "utf16le") == 0 || strcmp(enc_opt, "utf-16le") == 0) {
        if (!decode_utf16_bom_to_utf8(raw, raw_len, true, owned_utf8)) {
            fprintf(stderr, "error: invalid UTF-16LE input\n");
            return false;
        }
        *out_utf8_ptr = (const uint8_t *)owned_utf8->data;
        *out_utf8_len = owned_utf8->len;
        return true;
    }
    if (strcmp(enc_opt, "utf16be") == 0 || strcmp(enc_opt, "utf-16be") == 0) {
        if (!decode_utf16_bom_to_utf8(raw, raw_len, false, owned_utf8)) {
            fprintf(stderr, "error: invalid UTF-16BE input\n");
            return false;
        }
        *out_utf8_ptr = (const uint8_t *)owned_utf8->data;
        *out_utf8_len = owned_utf8->len;
        return true;
    }

#ifdef IKB_HAVE_ICONV
    const char *ic_name = enc_opt;
    if (strcmp(enc_opt, "gb18030") == 0) ic_name = "GB18030";
    else if (strcmp(enc_opt, "gbk") == 0) ic_name = "GBK";
    else if (strcmp(enc_opt, "big5") == 0) ic_name = "BIG5";

    if (!transcode_with_iconv_to_utf8(raw, raw_len, ic_name, owned_utf8)
        || !is_strict_utf8_buf((const uint8_t *)owned_utf8->data, owned_utf8->len)) {
        sb_free(owned_utf8);
        fprintf(stderr, "error: failed to convert input using encoding '%s'\n", enc_opt);
        return false;
    }
    *out_utf8_ptr = (const uint8_t *)owned_utf8->data;
    *out_utf8_len = owned_utf8->len;
    return true;
#else
    fprintf(stderr, "error: --encoding '%s' requires iconv support on this platform\n", enc_opt);
    return false;
#endif
}

/* Normalize whole input buffer into '\n'-separated UTF-8 text:
 * - Strip leading UTF-8 BOM
 * - Normalize "\r\n", "\r", and U+2029 to "\n"
 * - Replace '\t' with ' '
 * - Strip disallowed C0/DEL/C1 and non-display zero-width chars + U+FFFC
 * - Preserve U+00AD, U+2028, U+200D
 * - Trim trailing ASCII spaces at end of each line so whitespace-only lines become empty */
static bool normalize_txt_stream(const uint8_t *raw, size_t raw_len, str_buf_t *out_norm) {
    memset(out_norm, 0, sizeof(*out_norm));
    size_t pos = 0u;
    if (raw_len >= 3u && raw[0] == 0xEFu && raw[1] == 0xBBu && raw[2] == 0xBFu) {
        pos = 3u;
    }

    while (pos < raw_len) {
        uint32_t cp = 0u;
        size_t adv = utf8_decode_strict(raw + pos, raw_len - pos, &cp);
        if (adv == 0u) {
            fprintf(stderr, "error: invalid UTF-8 sequence at byte offset %zu\n", pos);
            sb_free(out_norm);
            return false;
        }
        pos += adv;

        if (cp == 0x0Du) {
            if (pos < raw_len && raw[pos] == 0x0Au) {
                pos++;
            }
            cp = 0x0Au;
        } else if (cp == 0x2029u) {
            cp = 0x0Au;
        }

        if (cp == 0x0Au) {
            while (out_norm->len > 0u && out_norm->data[out_norm->len - 1u] == ' ') {
                out_norm->len--;
            }
            if (!sb_append_ch(out_norm, '\n')) {
                sb_free(out_norm);
                return false;
            }
            continue;
        }

        if (cp == 0x09u) {
            if (!sb_append_ch(out_norm, ' ')) {
                sb_free(out_norm);
                return false;
            }
            continue;
        }

        if (cp < 0x20u || (cp >= 0x7Fu && cp <= 0x9Fu) || should_strip_non_display_cp(cp)) {
            continue;
        }

        if (!sb_append_utf8_cp(out_norm, cp)) {
            sb_free(out_norm);
            return false;
        }
    }

    while (out_norm->len > 0u && out_norm->data[out_norm->len - 1u] == ' ') {
        out_norm->len--;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * Heuristic Chinese & English Chapter / Volume / Section Heading Detection
 * ------------------------------------------------------------------------- */
typedef enum {
    TXT_HDG_NONE    = 0,
    TXT_HDG_VOLUME  = 1,
    TXT_HDG_CHAPTER = 2,
    TXT_HDG_SECTION = 3
} txt_heading_kind_t;

static bool is_horiz_trim_cp(uint32_t cp) {
    return cp == 0x20u || cp == 0xA0u || cp == 0x3000u;
}

static void trim_heading_candidate(const char *line, size_t len,
                                   const char **out_ptr, size_t *out_len) {
    size_t s = 0u;
    while (s < len) {
        uint32_t cp = 0u;
        size_t adv = utf8_decode_strict((const uint8_t *)line + s, len - s, &cp);
        if (adv == 0u || !is_horiz_trim_cp(cp)) {
            break;
        }
        s += adv;
    }

    size_t e = len;
    while (e > s) {
        size_t back = e - 1u;
        while (back > s && ((uint8_t)line[back] & 0xC0u) == 0x80u) {
            back--;
        }
        uint32_t cp = 0u;
        size_t adv = utf8_decode_strict((const uint8_t *)line + back, e - back, &cp);
        if (adv == 0u || !is_horiz_trim_cp(cp)) {
            break;
        }
        e = back;
    }

    *out_ptr = line + s;
    *out_len = e - s;
}

static bool is_cjk_numeral_cp(uint32_t cp) {
    if ((cp >= (uint32_t)'0' && cp <= (uint32_t)'9')
        || (cp >= 0xFF10u && cp <= 0xFF19u)) {
        return true;
    }
    static const uint32_t k_nums[] = {
        0x96F6u, /* 零 */ 0x3007u, /* 〇 */ 0x4E00u, /* 一 */ 0x4E8Cu, /* 二 */
        0x4E09u, /* 三 */ 0x56DBu, /* 四 */ 0x4E94u, /* 五 */ 0x516Du, /* 六 */
        0x4E03u, /* 七 */ 0x516Bu, /* 八 */ 0x4E5Du, /* 九 */ 0x5341u, /* 十 */
        0x767Eu, /* 百 */ 0x5343u, /* 千 */ 0x4E07u, /* 万 */ 0x4E24u, /* 两 */
        0x58F9u, /* 壹 */ 0x8D30u, /* 贰 */ 0x53C1u, /* 叁 */ 0x8086u, /* 肆 */
        0x4F0Du, /* 伍 */ 0x9646u, /* 陆 */ 0x67D2u, /* 柒 */ 0x634Cu, /* 捌 */
        0x7396u, /* 玖 */ 0x62FEu, /* 拾 */ 0x4F70u, /* 佰 */ 0x4EDFu  /* 仟 */
    };
    for (size_t i = 0u; i < sizeof(k_nums) / sizeof(k_nums[0]); i++) {
        if (cp == k_nums[i]) {
            return true;
        }
    }
    return false;
}

static bool is_heading_sep_cp(uint32_t cp) {
    return cp == 0x20u || cp == 0xA0u || cp == 0x3000u
        || cp == (uint32_t)':' || cp == 0xFF1Au   /* : ： */
        || cp == (uint32_t)'!' || cp == 0xFF01u   /* ! ！ */
        || cp == (uint32_t)'?' || cp == 0xFF1Fu   /* ? ？ */
        || cp == (uint32_t)'-' || cp == 0x2014u   /* - — */
        || cp == (uint32_t)'.' || cp == 0x3001u   /* . 、 */
        || cp == 0x00B7u       || cp == 0x30FBu   /* · ・ */
        || cp == (uint32_t)',' || cp == 0xFF0Cu   /* , ， */
        || cp == (uint32_t)'(' || cp == 0xFF08u   /* ( （ */
        || cp == (uint32_t)'[' || cp == 0x3010u   /* [ 【 */
        || cp == 0x300Au       || cp == 0x300Cu;  /* 《 「 */
}

static bool slice_ends_with_cjk_period(const char *s, size_t len) {
    return len >= 3u
        && (uint8_t)s[len - 3u] == 0xE3u
        && (uint8_t)s[len - 2u] == 0x80u
        && (uint8_t)s[len - 1u] == 0x82u; /* U+3002 。 */
}

static bool slice_has_interior_sentence_stop(const char *s, size_t len) {
    size_t pos = 0u;
    while (pos < len) {
        uint32_t cp = 0u;
        size_t adv = utf8_decode_strict((const uint8_t *)s + pos, len - pos, &cp);
        if (adv == 0u) {
            break;
        }
        /* Reject semicolon anywhere, or period '。' strictly before the end of the line */
        if (cp == 0xFF1Bu /* ； */ || (cp == 0x3002u /* 。 */ && pos + adv < len)) {
            return true;
        }
        pos += adv;
    }
    return false;
}

static bool is_prose_particle_after_unit(const char *after_ptr, size_t rem_len, uint32_t cp) {
    /* Always block "第一章的..." / "第二节课..." */
    if (cp == 0x7684u /* 的 */ || cp == 0x8BFEu /* 课 */) {
        return true;
    }
    /* For postpositions (里/中/内/外), only treat as prose if followed by EOF/的/，/。/、,
     * so chapter titles starting with nouns like "内鬼" / "外地人" / "中央车站" are preserved! */
    if (cp == 0x91CCu /* 里 */ || cp == 0x4E2Du /* 中 */
        || cp == 0x5185u /* 内 */ || cp == 0x5916u /* 外 */) {
        size_t adv = utf8_decode_strict((const uint8_t *)after_ptr, rem_len, &cp);
        if (adv == 0u || adv == rem_len) {
            return true;
        }
        uint32_t ncp = 0u;
        if (utf8_decode_strict((const uint8_t *)after_ptr + adv, rem_len - adv, &ncp) > 0u) {
            return ncp == 0x7684u /* 的 */ || ncp == 0xFF0Cu /* ， */
                || ncp == 0x3002u /* 。 */ || ncp == 0x3001u /* 、 */;
        }
    }
    return false;
}

static bool ascii_istarts_with(const char *s, size_t len, const char *kw, size_t *out_kw_len) {
    size_t klen = strlen(kw);
    if (len < klen) {
        return false;
    }
    for (size_t i = 0u; i < klen; i++) {
        int a = tolower((unsigned char)s[i]);
        int b = tolower((unsigned char)kw[i]);
        if (a != b) {
            return false;
        }
    }
    *out_kw_len = klen;
    return true;
}

static bool is_en_number_or_roman_token(const char *s, size_t len) {
    if (len == 0u) {
        return false;
    }
    /* Skip leading spaces */
    size_t pos = 0u;
    while (pos < len && s[pos] == ' ') {
        pos++;
    }
    if (pos >= len) {
        return false;
    }
    size_t tok_start = pos;
    while (pos < len && isalnum((unsigned char)s[pos])) {
        pos++;
    }
    size_t tok_len = pos - tok_start;
    if (tok_len == 0u || tok_len > 24u) {
        return false;
    }
    if (pos < len) {
        char next_c = s[pos];
        if (next_c != ' ' && next_c != ':' && next_c != '.' && next_c != '-'
            && (uint8_t)next_c < 0x80u) {
            return false;
        }
    }

    /* 1. All ASCII digits */
    bool all_digits = true;
    for (size_t i = 0u; i < tok_len; i++) {
        if (!isdigit((unsigned char)s[tok_start + i])) {
            all_digits = false;
            break;
        }
    }
    if (all_digits) {
        return true;
    }

    /* 2. Roman numerals (up to 12 chars) */
    if (tok_len <= 12u) {
        bool all_roman = true;
        for (size_t i = 0u; i < tok_len; i++) {
            int c = toupper((unsigned char)s[tok_start + i]);
            if (c != 'I' && c != 'V' && c != 'X' && c != 'L'
                && c != 'C' && c != 'D' && c != 'M') {
                all_roman = false;
                break;
            }
        }
        if (all_roman) {
            return true;
        }
    }

    /* 3. Common English cardinal/ordinal number words */
    static const char *const k_words[] = {
        "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten",
        "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen",
        "eighteen", "nineteen", "twenty", "thirty", "forty", "fifty",
        "first", "second", "third", "fourth", "fifth", "sixth", "seventh", "eighth",
        "ninth", "tenth"
    };
    for (size_t w = 0u; w < sizeof(k_words) / sizeof(k_words[0]); w++) {
        if (strlen(k_words[w]) == tok_len) {
            bool match = true;
            for (size_t i = 0u; i < tok_len; i++) {
                if (tolower((unsigned char)s[tok_start + i]) != (unsigned char)k_words[w][i]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                return true;
            }
        }
    }
    return false;
}

static txt_heading_kind_t detect_txt_heading(const char *raw_line, size_t raw_len,
                                             const char **out_trimmed, size_t *out_trimmed_len) {
    const char *s = NULL;
    size_t len = 0u;
    trim_heading_candidate(raw_line, raw_len, &s, &len);
    *out_trimmed     = s;
    *out_trimmed_len = len;

    if (len == 0u || len > TXT2IKB_MAX_HEADING_BYTES) {
        return TXT_HDG_NONE;
    }

    /* Reject lines containing U+2028 soft line separator */
    for (size_t i = 0u; i + 2u < len; i++) {
        if ((uint8_t)s[i] == 0xE2u && (uint8_t)s[i + 1u] == 0x80u && (uint8_t)s[i + 2u] == 0xA8u) {
            return TXT_HDG_NONE;
        }
    }

    /* 1. Chinese "第[num]+[章回节卷集部篇]..." */
    uint32_t cp0 = 0u;
    size_t adv0 = utf8_decode_strict((const uint8_t *)s, len, &cp0);
    if (adv0 > 0u && cp0 == 0x7B2Cu /* 第 */) {
        size_t pos = adv0;
        size_t num_count = 0u;
        while (pos < len) {
            uint32_t ncp = 0u;
            size_t nadv = utf8_decode_strict((const uint8_t *)s + pos, len - pos, &ncp);
            if (nadv == 0u || !is_cjk_numeral_cp(ncp)) {
                break;
            }
            num_count++;
            pos += nadv;
        }
        if (num_count > 0u && pos < len) {
            uint32_t ucp = 0u;
            size_t uadv = utf8_decode_strict((const uint8_t *)s + pos, len - pos, &ucp);
            if (uadv > 0u) {
                txt_heading_kind_t hkind = TXT_HDG_NONE;
                bool require_sep = false;

                if (ucp == 0x5377u /* 卷 */) {
                    hkind = TXT_HDG_VOLUME;
                } else if (ucp == 0x96C6u /* 集 */ || ucp == 0x90E8u /* 部 */ || ucp == 0x7BC7u /* 篇 */) {
                    hkind = TXT_HDG_VOLUME;
                    require_sep = true;
                } else if (ucp == 0x7AE0u /* 章 */ || ucp == 0x56DEu /* 回 */) {
                    hkind = TXT_HDG_CHAPTER;
                } else if (ucp == 0x8282u /* 节 */) {
                    hkind = TXT_HDG_SECTION;
                    require_sep = true;
                }

                if (hkind != TXT_HDG_NONE) {
                    size_t after = pos + uadv;
                    if (after == len) {
                        return hkind;
                    }
                    uint32_t rcp = 0u;
                    size_t radv = utf8_decode_strict((const uint8_t *)s + after, len - after, &rcp);
                    if (radv > 0u) {
                        bool comma_period_dialogue =
                            (rcp == (uint32_t)',' || rcp == 0xFF0Cu /* ， */
                             || rcp == (uint32_t)'.' || rcp == 0x3002u /* 。 */)
                            && slice_ends_with_cjk_period(s, len);
                        if (comma_period_dialogue) {
                            return TXT_HDG_NONE;
                        }
                        if (slice_has_interior_sentence_stop(s + after, len - after)) {
                            return TXT_HDG_NONE;
                        }
                        if (is_heading_sep_cp(rcp)) {
                            return hkind;
                        }
                        if (!require_sep
                            && len <= 108u
                            && !is_prose_particle_after_unit(s + after, len - after, rcp)) {
                            return hkind;
                        }
                    }
                }
            }
        }
    }

    /* 2. Special Chinese chapter markers: 序章, 序言, 序幕, 序, 楔子, 引子, 前言, 自序, 后记, 尾声, 终章, 附录, 番外 */
    static const char *const k_zh_specials[] = {
        "序章", "序言", "序幕", "楔子", "引子", "前言", "自序", "代序",
        "后记", "尾声", "终章", "附录", "序", "跋"
    };
    for (size_t i = 0u; i < sizeof(k_zh_specials) / sizeof(k_zh_specials[0]); i++) {
        size_t kw_len = strlen(k_zh_specials[i]);
        if (len >= kw_len && memcmp(s, k_zh_specials[i], kw_len) == 0) {
            if (len == kw_len) {
                return TXT_HDG_CHAPTER;
            }
            uint32_t rcp = 0u;
            size_t radv = utf8_decode_strict((const uint8_t *)s + kw_len, len - kw_len, &rcp);
            if (radv > 0u && is_heading_sep_cp(rcp)) {
                return TXT_HDG_CHAPTER;
            }
        }
    }

    /* "番外..." (allows "番外", "番外一 ...", "番外篇 ...", "番外：...") */
    if (len >= 6u && memcmp(s, "番外", 6u) == 0) {
        if (len == 6u) {
            return TXT_HDG_CHAPTER;
        }
        uint32_t rcp = 0u;
        size_t radv = utf8_decode_strict((const uint8_t *)s + 6u, len - 6u, &rcp);
        if (radv > 0u) {
            if (is_heading_sep_cp(rcp)
                || ((is_cjk_numeral_cp(rcp) || rcp == 0x7BC7u /* 篇 */ || rcp == 0x4E4Bu /* 之 */)
                    && !slice_has_interior_sentence_stop(s + 6u, len - 6u))) {
                return TXT_HDG_CHAPTER;
            }
        }
    }

    /* 3. English volume/part/book & chapter/prologue/epilogue headings */
    size_t kw_len = 0u;
    if (ascii_istarts_with(s, len, "part ", &kw_len)
        || ascii_istarts_with(s, len, "book ", &kw_len)
        || ascii_istarts_with(s, len, "volume ", &kw_len)
        || ascii_istarts_with(s, len, "vol. ", &kw_len)) {
        if (is_en_number_or_roman_token(s + kw_len, len - kw_len)) {
            return TXT_HDG_VOLUME;
        }
    }

    if (ascii_istarts_with(s, len, "chapter ", &kw_len)) {
        if (is_en_number_or_roman_token(s + kw_len, len - kw_len)) {
            return TXT_HDG_CHAPTER;
        }
    }

    static const char *const k_en_specials[] = {
        "prologue", "epilogue", "preface", "foreword", "afterword"
    };
    for (size_t i = 0u; i < sizeof(k_en_specials) / sizeof(k_en_specials[0]); i++) {
        if (ascii_istarts_with(s, len, k_en_specials[i], &kw_len)) {
            if (len == kw_len) {
                return TXT_HDG_CHAPTER;
            }
            uint32_t rcp = 0u;
            size_t radv = utf8_decode_strict((const uint8_t *)s + kw_len, len - kw_len, &rcp);
            if (radv > 0u && is_heading_sep_cp(rcp) && len <= 80u) {
                return TXT_HDG_CHAPTER;
            }
        }
    }

    return TXT_HDG_NONE;
}

/* -------------------------------------------------------------------------
 * Paragraph-based Logical Chapter & Oversize Splitter
 * ------------------------------------------------------------------------- */
typedef struct {
    const char *text;
    uint32_t    len;
    uint8_t     heading_level; /* 0 = normal paragraph, 1..6 = IKB_SPAN_HEADING */
    bool        emit_toc;
    uint8_t     toc_level;
} txt_para_t;

typedef struct {
    txt_para_t *paras;
    size_t      count;
    size_t      cap;
} logical_ch_t;

static bool lch_push_para(logical_ch_t *ch, const char *text, uint32_t len,
                          uint8_t heading_level, bool emit_toc, uint8_t toc_level) {
    if (ch->count == ch->cap) {
        size_t ncap = (ch->cap == 0u) ? 32u : ch->cap * 2u;
        txt_para_t *p = (txt_para_t *)realloc(ch->paras, ncap * sizeof(txt_para_t));
        if (p == NULL) {
            return false;
        }
        ch->paras = p;
        ch->cap   = ncap;
    }
    ch->paras[ch->count].text          = text;
    ch->paras[ch->count].len           = len;
    ch->paras[ch->count].heading_level = heading_level;
    ch->paras[ch->count].emit_toc      = emit_toc;
    ch->paras[ch->count].toc_level     = toc_level;
    ch->count++;
    return true;
}

static void lch_trim_trailing_blank_paras(logical_ch_t *ch) {
    while (ch->count > 0u && ch->paras[ch->count - 1u].len == 0u && !ch->paras[ch->count - 1u].emit_toc) {
        ch->count--;
    }
}

typedef struct {
    const char        *ptr;
    size_t             len;
    const char        *trimmed_ptr;
    size_t             trimmed_len;
    txt_heading_kind_t hkind;
} raw_line_t;

typedef struct {
    ikb_grow_io_t ikc_buf;
} built_ch_t;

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

static bool emit_physical_chapter_slice(const txt_para_t *paras, size_t count,
                                        uint32_t chapter_index, bool raw_text,
                                        built_ch_t **inout_chs, uint32_t *inout_ch_count, uint32_t *inout_ch_cap,
                                        ikb_toc_input_t **inout_tocs, uint32_t *inout_toc_count, uint32_t *inout_toc_cap) {
    str_buf_t text_sb;
    memset(&text_sb, 0, sizeof(text_sb));

    ikb_span_t *spans = NULL;
    uint32_t span_count = 0u;
    uint32_t span_cap   = 0u;

    for (size_t i = 0u; i < count; i++) {
        if (i > 0u) {
            if (!sb_append_ch(&text_sb, '\n')) {
                free(spans);
                sb_free(&text_sb);
                return false;
            }
        }
        if (text_sb.len > (size_t)UINT32_MAX - (size_t)paras[i].len) {
            free(spans);
            sb_free(&text_sb);
            return false;
        }
        uint32_t para_off = (uint32_t)text_sb.len;
        if (!sb_append(&text_sb, paras[i].text, paras[i].len)) {
            free(spans);
            sb_free(&text_sb);
            return false;
        }

        if (paras[i].heading_level > 0u && paras[i].len > 0u) {
            if (span_count == span_cap) {
                uint32_t ncap = (span_cap == 0u) ? 8u : span_cap * 2u;
                ikb_span_t *ns = (ikb_span_t *)realloc(spans, (size_t)ncap * sizeof(ikb_span_t));
                if (ns == NULL) {
                    free(spans);
                    sb_free(&text_sb);
                    return false;
                }
                spans    = ns;
                span_cap = ncap;
            }
            spans[span_count].text_offset = para_off;
            spans[span_count].length      = paras[i].len;
            spans[span_count].kind        = IKB_SPAN_HEADING;
            spans[span_count].arg         = paras[i].heading_level;
            spans[span_count].flags       = 0u;
            span_count++;
        }

        if (paras[i].emit_toc) {
            if (*inout_toc_count == *inout_toc_cap) {
                uint32_t ncap = (*inout_toc_cap == 0u) ? 32u : (*inout_toc_cap) * 2u;
                ikb_toc_input_t *nt = (ikb_toc_input_t *)realloc(*inout_tocs, (size_t)ncap * sizeof(ikb_toc_input_t));
                if (nt == NULL) {
                    free(spans);
                    sb_free(&text_sb);
                    return false;
                }
                *inout_tocs    = nt;
                *inout_toc_cap = ncap;
            }
            uint16_t tlen = (paras[i].len > 65535u) ? 65535u : (uint16_t)paras[i].len;
            /* Ensure UTF-8 safe truncation if > 65535 (headings are <= 120 B anyway) */
            while (tlen > 0u && tlen < paras[i].len && ((uint8_t)paras[i].text[tlen] & 0xC0u) == 0x80u) {
                tlen--;
            }
            ikb_toc_input_t *te = &(*inout_tocs)[*inout_toc_count];
            memset(te, 0, sizeof(*te));
            te->chapter_index = chapter_index;
            te->text_offset   = para_off;
            te->title         = paras[i].text;
            te->title_len     = tlen;
            te->level         = paras[i].toc_level;
            te->flags         = 0u;
            (*inout_toc_count)++;
        }
    }

    /* §4.5 rule 1: Text MUST NOT end with '\n' */
    while (text_sb.len > 0u && text_sb.data[text_sb.len - 1u] == '\n') {
        text_sb.len--;
    }

    if (*inout_ch_count == *inout_ch_cap) {
        uint32_t ncap = (*inout_ch_cap == 0u) ? 32u : (*inout_ch_cap) * 2u;
        built_ch_t *nc = (built_ch_t *)realloc(*inout_chs, (size_t)ncap * sizeof(built_ch_t));
        if (nc == NULL) {
            free(spans);
            sb_free(&text_sb);
            return false;
        }
        *inout_chs    = nc;
        *inout_ch_cap = ncap;
    }

    built_ch_t *dst_ch = &(*inout_chs)[*inout_ch_count];
    ikb_io_t ch_io;
    ikb_grow_io_init(&dst_ch->ikc_buf, false, &ch_io);

    ikc_build_meta_t cmeta;
    memset(&cmeta, 0, sizeof(cmeta));
    cmeta.chapter_uid   = chapter_index;
    cmeta.flags         = 0u;
    cmeta.text_codec    = raw_text ? (uint8_t)IKB_CODEC_RAW : (uint8_t)IKB_CODEC_LZ4_RAW;
    cmeta.compute_utf16 = true;
    cmeta.text          = (text_sb.len > 0u) ? text_sb.data : "";
    cmeta.text_size     = (uint32_t)text_sb.len;
    cmeta.spans         = spans;
    cmeta.span_count    = span_count;

    ikc_header_t ch_hdr;
    ikb_err_t err = ikc_write(&ch_io, &cmeta, NULL, NULL, ikb_stdio_alloc_ptr(), &ch_hdr);
    free(spans);
    sb_free(&text_sb);

    if (err != IKB_OK) {
        ikb_grow_io_free(&dst_ch->ikc_buf);
        fprintf(stderr, "error: ikc_write(chapter %u) failed: %s\n", chapter_index, ikb_err_str(err));
        return false;
    }

    (*inout_ch_count)++;
    return true;
}

static bool split_and_emit_logical_chapter(logical_ch_t *lch, uint32_t max_chapter_bytes, bool raw_text,
                                           built_ch_t **inout_chs, uint32_t *inout_ch_count, uint32_t *inout_ch_cap,
                                           ikb_toc_input_t **inout_tocs, uint32_t *inout_toc_count, uint32_t *inout_toc_cap) {
    lch_trim_trailing_blank_paras(lch);
    if (lch->count == 0u) {
        return emit_physical_chapter_slice(
            NULL, 0u, *inout_ch_count, raw_text,
            inout_chs, inout_ch_count, inout_ch_cap,
            inout_tocs, inout_toc_count, inout_toc_cap
        );
    }

    size_t start = 0u;
    while (start < lch->count) {
        /* Skip leading blank paragraphs created when splitting with --keep-blank-lines */
        while (start < lch->count && lch->paras[start].len == 0u && !lch->paras[start].emit_toc) {
            start++;
        }
        if (start >= lch->count) {
            break;
        }

        /* A single paragraph may exceed the device's entire chapter budget.
         * Emit complete UTF-8 scalars without inserting a separator. Leave
         * the final remainder for the normal paragraph packer below. */
        txt_para_t *first = &lch->paras[start];
        while (max_chapter_bytes > 0u && first->len > max_chapter_bytes) {
            if (first->emit_toc) {
                fprintf(stderr, "error: --max-chapter-bytes too small for an intact heading\n");
                return false;
            }
            txt_para_t part = *first;
            part.len = max_chapter_bytes;
            while (part.len > 0u && ((uint8_t)part.text[part.len] & 0xC0u) == 0x80u) {
                part.len--;
            }
            if (part.len == 0u) {
                fprintf(stderr, "error: --max-chapter-bytes too small for a UTF-8 character\n");
                return false;
            }
            if (!emit_physical_chapter_slice(&part, 1u, *inout_ch_count, raw_text,
                                              inout_chs, inout_ch_count, inout_ch_cap,
                                              inout_tocs, inout_toc_count, inout_toc_cap)) {
                return false;
            }
            first->text += part.len;
            first->len -= part.len;
        }

        size_t end = start + 1u;
        uint64_t acc_bytes = (uint64_t)first->len;

        while (end < lch->count) {
            uint64_t next_bytes = acc_bytes + 1ull + (uint64_t)lch->paras[end].len;
            if (max_chapter_bytes > 0u && next_bytes > (uint64_t)max_chapter_bytes) {
                break;
            }
            acc_bytes = next_bytes;
            end++;
        }

        /* Trim trailing empty paragraphs or trailing orphan heading on this split slice */
        size_t clean_end = end;
        while (clean_end > start + 1u
               && ((lch->paras[clean_end - 1u].len == 0u && !lch->paras[clean_end - 1u].emit_toc)
                   || (clean_end < lch->count && lch->paras[clean_end - 1u].heading_level > 0u))) {
            clean_end--;
        }

        if (!emit_physical_chapter_slice(
                lch->paras + start, clean_end - start, *inout_ch_count, raw_text,
                inout_chs, inout_ch_count, inout_ch_cap,
                inout_tocs, inout_toc_count, inout_toc_cap)) {
            return false;
        }

        start = clean_end;
    }

    return true;
}

/* -------------------------------------------------------------------------
 * CLI Parsing & Main Entry
 * ------------------------------------------------------------------------- */
static bool parse_u32_str(const char *s, uint32_t *out) {
    if (s == NULL || *s == '\0') {
        return false;
    }
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v > 0xFFFFFFFFul) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool parse_u64_str(const char *s, uint64_t *out) {
    if (s == NULL || *s == '\0') {
        return false;
    }
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = (uint64_t)v;
    return true;
}

static bool append_meta_str_grow(uint8_t **buf, size_t *cap, size_t *len,
                                 uint16_t tag, const char *val) {
    size_t vlen = strlen(val);
    if (vlen > 65535u) {
        return false;
    }
    size_t need = *len + 4u + vlen;
    if (need > *cap) {
        size_t ncap = (*cap == 0u) ? 4096u : *cap * 2u;
        while (ncap < need) {
            ncap *= 2u;
        }
        uint8_t *nb = (uint8_t *)realloc(*buf, ncap);
        if (nb == NULL) {
            return false;
        }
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
        if (nb == NULL) {
            return false;
        }
        *buf = nb;
        *cap = ncap;
    }
    return ikb_meta_append_u64(*buf, *cap, len, tag, val) == IKB_OK;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s <input.txt> -o <output.ikb> [options]\n"
        "Options:\n"
        "  -o, --out <output.ikb>      Output .ikb path\n"
        "  --title <TITLE>             Book title\n"
        "  --author <AUTHOR>           Book author (repeatable)\n"
        "  --lang <LANG>               BCP-47 language tag (e.g. zh-CN, en)\n"
        "  --book-id <ID>              Stable book identifier\n"
        "  --max-chapter-bytes <BYTES> Split by paragraph, then UTF-8 character if necessary (default %u, 0=disable)\n"
        "  --encoding <ENC>            Input encoding: auto|utf8|gb18030|gbk|utf16le|utf16be (default auto)\n"
        "  --raw-text                  Store chapter text uncompressed (IKB_CODEC_RAW)\n"
        "  --keep-blank-lines          Preserve blank lines inside chapters instead of collapsing\n"
        "  --timestamp <UNIX_SEC>      Write CREATED_AT timestamp (overridden by SOURCE_DATE_EPOCH)\n",
        prog, TXT2IKB_DEFAULT_MAX_CH_BYTES);
}

int main(int argc, char **argv) {
    const char *input_path  = NULL;
    const char *output_path = NULL;
    const char *opt_title   = NULL;
    const char *opt_lang    = NULL;
    const char *opt_book_id = NULL;
    const char *opt_enc     = "auto";
    const char **authors    = (const char **)calloc((size_t)argc + 1u, sizeof(const char *));
    size_t author_count     = 0u;

    uint32_t max_chapter_bytes = TXT2IKB_DEFAULT_MAX_CH_BYTES;
    bool raw_text              = false;
    bool keep_blank_lines      = false;
    bool has_ts_arg            = false;
    uint64_t ts_arg            = 0ull;

    if (authors == NULL) {
        return 1;
    }

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if ((strcmp(a, "-o") == 0 || strcmp(a, "--out") == 0) && i + 1 < argc) {
            output_path = argv[++i];
        } else if (strcmp(a, "--title") == 0 && i + 1 < argc) {
            opt_title = argv[++i];
        } else if (strcmp(a, "--author") == 0 && i + 1 < argc) {
            authors[author_count++] = argv[++i];
        } else if (strcmp(a, "--lang") == 0 && i + 1 < argc) {
            opt_lang = argv[++i];
        } else if (strcmp(a, "--book-id") == 0 && i + 1 < argc) {
            opt_book_id = argv[++i];
        } else if (strcmp(a, "--max-chapter-bytes") == 0 && i + 1 < argc) {
            if (!parse_u32_str(argv[++i], &max_chapter_bytes)) {
                fprintf(stderr, "error: invalid --max-chapter-bytes\n");
                free(authors);
                return 2;
            }
        } else if (strcmp(a, "--encoding") == 0 && i + 1 < argc) {
            opt_enc = argv[++i];
        } else if (strcmp(a, "--raw-text") == 0) {
            raw_text = true;
        } else if (strcmp(a, "--keep-blank-lines") == 0) {
            keep_blank_lines = true;
        } else if (strcmp(a, "--timestamp") == 0 && i + 1 < argc) {
            if (!parse_u64_str(argv[++i], &ts_arg)) {
                fprintf(stderr, "error: invalid --timestamp\n");
                free(authors);
                return 2;
            }
            has_ts_arg = true;
        } else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            print_usage(argv[0]);
            free(authors);
            return 0;
        } else if (a[0] == '-') {
            fprintf(stderr, "error: unknown or incomplete option '%s'\n", a);
            print_usage(argv[0]);
            free(authors);
            return 2;
        } else if (input_path == NULL) {
            input_path = a;
        } else {
            fprintf(stderr, "error: unexpected positional argument '%s'\n", a);
            print_usage(argv[0]);
            free(authors);
            return 2;
        }
    }

    if (input_path == NULL || output_path == NULL) {
        print_usage(argv[0]);
        free(authors);
        return 2;
    }

    int rc = 1;
    uint8_t *raw_file = NULL;
    size_t raw_size   = 0u;
    str_buf_t norm_sb;
    memset(&norm_sb, 0, sizeof(norm_sb));

    raw_line_t *lines = NULL;
    size_t line_count = 0u;
    size_t line_cap   = 0u;

    logical_ch_t *lchs = NULL;
    size_t lch_count   = 0u;
    size_t lch_cap     = 0u;

    built_ch_t *built_chs = NULL;
    uint32_t built_count  = 0u;
    uint32_t built_cap    = 0u;

    ikb_toc_input_t *tocs = NULL;
    uint32_t toc_count    = 0u;
    uint32_t toc_cap      = 0u;

    uint8_t *meta_buf = NULL;
    size_t meta_cap   = 0u;
    size_t meta_len   = 0u;

    /* 1. Build Metadata TLV buffer (§5.3) */
    if (opt_title != NULL && !append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_TITLE, opt_title)) {
        fprintf(stderr, "error: invalid --title UTF-8 string\n");
        goto cleanup;
    }
    for (size_t i = 0u; i < author_count; i++) {
        if (!append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_AUTHOR, authors[i])) {
            fprintf(stderr, "error: invalid --author UTF-8 string\n");
            goto cleanup;
        }
    }
    if (opt_lang != NULL && !append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_LANG, opt_lang)) {
        fprintf(stderr, "error: invalid --lang UTF-8 string\n");
        goto cleanup;
    }
    if (opt_book_id != NULL && !append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_BOOK_ID, opt_book_id)) {
        fprintf(stderr, "error: invalid --book-id UTF-8 string\n");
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
    if (!append_meta_str_grow(&meta_buf, &meta_cap, &meta_len, IKB_META_GENERATOR, TXT2IKB_GENERATOR)) {
        goto cleanup;
    }

    /* 2. Slurp, transcode if needed (UTF-16 BOM / GB18030), & normalize TXT */
    raw_file = slurp_file(input_path, &raw_size);
    if (raw_file == NULL) {
        fprintf(stderr, "error: cannot read '%s': %s\n", input_path, strerror(errno));
        goto cleanup;
    }
    const uint8_t *utf8_in_ptr = NULL;
    size_t utf8_in_len         = 0u;
    str_buf_t transcoded_sb;
    memset(&transcoded_sb, 0, sizeof(transcoded_sb));
    if (!decode_txt_encoding_to_utf8(raw_file, raw_size, opt_enc, &utf8_in_ptr, &utf8_in_len, &transcoded_sb)) {
        free(raw_file);
        raw_file = NULL;
        goto cleanup;
    }
    bool norm_ok = normalize_txt_stream(utf8_in_ptr, utf8_in_len, &norm_sb);
    sb_free(&transcoded_sb);
    free(raw_file);
    raw_file = NULL;
    if (!norm_ok) {
        goto cleanup;
    }

    /* 3. Split into lines and classify headings */
    bool has_volume  = false;
    bool has_chapter = false;
    bool has_section = false;

    size_t cursor = 0u;
    while (cursor <= norm_sb.len) {
        size_t nl = cursor;
        while (nl < norm_sb.len && norm_sb.data[nl] != '\n') {
            nl++;
        }
        const char *lptr = (norm_sb.len > 0u) ? (norm_sb.data + cursor) : "";
        size_t llen = nl - cursor;

        if (line_count == line_cap) {
            size_t ncap = (line_cap == 0u) ? 256u : line_cap * 2u;
            raw_line_t *nl_arr = (raw_line_t *)realloc(lines, ncap * sizeof(raw_line_t));
            if (nl_arr == NULL) {
                goto cleanup;
            }
            lines    = nl_arr;
            line_cap = ncap;
        }

        const char *tptr = lptr;
        size_t tlen = llen;
        txt_heading_kind_t hk = detect_txt_heading(lptr, llen, &tptr, &tlen);
        lines[line_count].ptr         = lptr;
        lines[line_count].len         = llen;
        lines[line_count].trimmed_ptr = tptr;
        lines[line_count].trimmed_len = tlen;
        lines[line_count].hkind       = hk;
        line_count++;

        if (hk == TXT_HDG_VOLUME)       has_volume  = true;
        else if (hk == TXT_HDG_CHAPTER) has_chapter = true;
        else if (hk == TXT_HDG_SECTION) has_section = true;

        if (nl >= norm_sb.len) {
            break;
        }
        cursor = nl + 1u;
    }
    (void)has_section;

    /* 4. Group lines into logical chapters */
    for (size_t i = 0u; i < line_count; i++) {
        const raw_line_t *ln = &lines[i];

        if (ln->hkind != TXT_HDG_NONE) {
            uint8_t h_arg   = 1u;
            uint8_t toc_lvl = 0u;
            bool starts_new_ch = true;

            if (ln->hkind == TXT_HDG_VOLUME) {
                h_arg   = 1u;
                toc_lvl = 0u;
                starts_new_ch = true;
            } else if (ln->hkind == TXT_HDG_CHAPTER) {
                h_arg   = has_volume ? 2u : 1u;
                toc_lvl = has_volume ? 1u : 0u;
                starts_new_ch = true;
            } else { /* TXT_HDG_SECTION */
                if (has_chapter) {
                    h_arg   = has_volume ? 3u : 2u;
                    toc_lvl = has_volume ? 2u : 1u;
                    starts_new_ch = (lch_count == 0u);
                } else if (has_volume) {
                    h_arg   = 2u;
                    toc_lvl = 1u;
                    starts_new_ch = true;
                } else {
                    h_arg   = 1u;
                    toc_lvl = 0u;
                    starts_new_ch = true;
                }
            }

            if (starts_new_ch) {
                /* If current logical chapter exists and is empty (only blank lines), reuse it */
                if (lch_count > 0u) {
                    lch_trim_trailing_blank_paras(&lchs[lch_count - 1u]);
                }
                if (lch_count == 0u || lchs[lch_count - 1u].count > 0u) {
                    if (lch_count == lch_cap) {
                        size_t ncap = (lch_cap == 0u) ? 32u : lch_cap * 2u;
                        logical_ch_t *nc = (logical_ch_t *)realloc(lchs, ncap * sizeof(logical_ch_t));
                        if (nc == NULL) {
                            goto cleanup;
                        }
                        lchs    = nc;
                        lch_cap = ncap;
                    }
                    memset(&lchs[lch_count], 0, sizeof(logical_ch_t));
                    lch_count++;
                }
            }

            if (!lch_push_para(&lchs[lch_count - 1u],
                               ln->trimmed_ptr, (uint32_t)ln->trimmed_len,
                               h_arg, true, toc_lvl)) {
                goto cleanup;
            }
            continue;
        }

        /* Non-heading line */
        if (ln->len == 0u) {
            if (!keep_blank_lines) {
                continue;
            }
            /* Skip leading blank lines at start of logical chapter */
            if (lch_count == 0u || lchs[lch_count - 1u].count == 0u) {
                continue;
            }
            if (!lch_push_para(&lchs[lch_count - 1u], "", 0u, 0u, false, 0u)) {
                goto cleanup;
            }
            continue;
        }

        if (lch_count == 0u) {
            lchs = (logical_ch_t *)calloc(16u, sizeof(logical_ch_t));
            if (lchs == NULL) {
                goto cleanup;
            }
            lch_cap   = 16u;
            lch_count = 1u;
        }

        if (!lch_push_para(&lchs[lch_count - 1u], ln->ptr, (uint32_t)ln->len, 0u, false, 0u)) {
            goto cleanup;
        }
    }

    /* Guarantee >= 1 chapter even on empty / whitespace-only input (§5.2) */
    if (lch_count == 0u) {
        lchs = (logical_ch_t *)calloc(1u, sizeof(logical_ch_t));
        if (lchs == NULL) {
            goto cleanup;
        }
        lch_cap   = 1u;
        lch_count = 1u;
    }

    /* 5. Split oversize logical chapters on paragraph boundaries & serialize IKC1 blocks */
    for (size_t c = 0u; c < lch_count; c++) {
        if (!split_and_emit_logical_chapter(
                &lchs[c], max_chapter_bytes, raw_text,
                &built_chs, &built_count, &built_cap,
                &tocs, &toc_count, &toc_cap)) {
            goto cleanup;
        }
    }

    /* Normalize TOC levels per §5.5 (first = 0, step <= 1) */
    normalize_toc_levels(tocs, toc_count);

    /* 6. Stream-merge IKC1 chapters into final .ikb and publish atomically (§5.7, §6.3) */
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
        &merger, &dst_io, &mbuf, NULL,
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
        err = ikb_merge_add_ikc(&merger, &src_io, false);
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
    free(raw_file);
    free(meta_buf);
    free(tocs);
    for (uint32_t c = 0u; c < built_count; c++) {
        ikb_grow_io_free(&built_chs[c].ikc_buf);
    }
    free(built_chs);
    for (size_t c = 0u; c < lch_count; c++) {
        free(lchs[c].paras);
    }
    free(lchs);
    free(lines);
    sb_free(&norm_sb);
    free(authors);
    return rc;
}
