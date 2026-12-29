#ifndef IKB_INTERNAL_H
#define IKB_INTERNAL_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ikb/ikb_codec.h"
#include "ikb/ikb_types.h"

/* -------------------------------------------------------------------------
 * Explicit little-endian load/store helpers (design.md §3.1)
 * ZERO struct pointer casts or unaligned host-endian loads on wire buffers.
 * ------------------------------------------------------------------------- */
static inline uint16_t rd_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t rd_u32_le(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static inline uint64_t rd_u64_le(const uint8_t *p) {
    return (uint64_t)rd_u32_le(p) | ((uint64_t)rd_u32_le(p + 4) << 32);
}

static inline void wr_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void wr_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void wr_u64_le(uint8_t *p, uint64_t v) {
    wr_u32_le(p, (uint32_t)(v & 0xFFFFFFFFull));
    wr_u32_le(p + 4, (uint32_t)(v >> 32));
}

/* -------------------------------------------------------------------------
 * Alignment and 64-bit / size_t overflow-safe bounds helpers (design.md §6.1)
 * ------------------------------------------------------------------------- */
static inline bool ikb_align4_u64(uint64_t x, uint64_t *out) {
    if (x > UINT64_MAX - 3ull) {
        return false;
    }
    *out = (x + 3ull) & ~3ull;
    return true;
}

static inline bool ikb_align4_u32(uint32_t x, uint32_t *out) {
    if (x > UINT32_MAX - 3u) {
        return false;
    }
    *out = (x + 3u) & ~3u;
    return true;
}

static inline bool ikb_range_in_bounds_u64(uint64_t off, uint64_t size, uint64_t limit) {
    return off <= limit && size <= limit - off;
}

static inline bool ikb_range_in_bounds_u32(uint32_t off, uint32_t size, uint32_t limit) {
    return off <= limit && size <= limit - off;
}

static inline bool ikb_add_size(size_t a, size_t b, size_t *out) {
    if (a > SIZE_MAX - b) {
        return false;
    }
    *out = a + b;
    return true;
}

static inline bool ikb_mul_size(size_t a, size_t b, size_t *out) {
    if (a != 0u && b > SIZE_MAX / a) {
        return false;
    }
    *out = a * b;
    return true;
}

static inline bool ikb_mul_u64(uint64_t a, uint64_t b, uint64_t *out) {
    if (a != 0ull && b > UINT64_MAX / a) {
        return false;
    }
    *out = a * b;
    return true;
}

static inline void ikb_resolve_limits(const ikb_limits_t *in, ikb_limits_t *out) {
    if (in != NULL) {
        *out = *in;
    } else {
        ikb_limits_default(out);
    }
}

/* -------------------------------------------------------------------------
 * Strict UTF-8 scalar validation helpers (design.md §3.1, §4.5)
 * Rejects overlong sequences, UTF-16 surrogates (U+D800..U+DFFF), > U+10FFFF,
 * and truncated sequences.
 * ------------------------------------------------------------------------- */
static inline size_t ikb_utf8_decode_one(const uint8_t *s, size_t len, uint32_t *out_cp) {
    if (len == 0u) {
        return 0u;
    }
    uint8_t b0 = s[0];
    if (b0 < 0x80u) {
        *out_cp = (uint32_t)b0;
        return 1u;
    }
    if (b0 < 0xC2u || b0 > 0xF4u) {
        return 0u;
    }
    if (b0 < 0xE0u) {
        if (len < 2u || (s[1] & 0xC0u) != 0x80u) {
            return 0u;
        }
        *out_cp = (((uint32_t)(b0 & 0x1Fu)) << 6) | (uint32_t)(s[1] & 0x3Fu);
        return 2u;
    }
    if (b0 < 0xF0u) {
        if (len < 3u || (s[1] & 0xC0u) != 0x80u || (s[2] & 0xC0u) != 0x80u) {
            return 0u;
        }
        if (b0 == 0xE0u && s[1] < 0xA0u) {
            return 0u; /* overlong */
        }
        if (b0 == 0xEDu && s[1] >= 0xA0u) {
            return 0u; /* UTF-16 surrogate U+D800..U+DFFF */
        }
        *out_cp = (((uint32_t)(b0 & 0x0Fu)) << 12)
                | (((uint32_t)(s[1] & 0x3Fu)) << 6)
                | (uint32_t)(s[2] & 0x3Fu);
        return 3u;
    }
    if (len < 4u || (s[1] & 0xC0u) != 0x80u || (s[2] & 0xC0u) != 0x80u || (s[3] & 0xC0u) != 0x80u) {
        return 0u;
    }
    if (b0 == 0xF0u && s[1] < 0x90u) {
        return 0u; /* overlong */
    }
    if (b0 == 0xF4u && s[1] >= 0x90u) {
        return 0u; /* > U+10FFFF */
    }
    *out_cp = (((uint32_t)(b0 & 0x07u)) << 18)
            | (((uint32_t)(s[1] & 0x3Fu)) << 12)
            | (((uint32_t)(s[2] & 0x3Fu)) << 6)
            | (uint32_t)(s[3] & 0x3Fu);
    return 4u;
}

static inline bool ikb_utf8_is_valid(const uint8_t *s, size_t len) {
    size_t pos = 0u;
    while (pos < len) {
        uint32_t cp = 0u;
        size_t adv = ikb_utf8_decode_one(s + pos, len - pos, &cp);
        if (adv == 0u) {
            return false;
        }
        pos += adv;
    }
    return true;
}

static inline bool ikb_utf8_is_boundary(const uint8_t *s, uint32_t text_len, uint32_t off) {
    if (off > text_len) {
        return false;
    }
    if (off == text_len) {
        return true;
    }
    return (s[off] & 0xC0u) != 0x80u;
}

/* Streaming UTF-8 validator state for zero-heap 256 B chunk passes */
typedef struct {
    uint8_t buf[4];
    uint8_t len;
} ikb_utf8_stream_t;

static inline void ikb_utf8_stream_init(ikb_utf8_stream_t *st) {
    st->len = 0u;
}

static inline size_t ikb_utf8_lead_expected_len(uint8_t b0) {
    if (b0 < 0x80u) return 1u;
    if (b0 < 0xC2u || b0 > 0xF4u) return 0u;
    if (b0 < 0xE0u) return 2u;
    if (b0 < 0xF0u) return 3u;
    return 4u;
}

static inline bool ikb_utf8_stream_feed(ikb_utf8_stream_t *st, const uint8_t *data, size_t n) {
    size_t pos = 0u;
    if (st->len > 0u) {
        size_t need = ikb_utf8_lead_expected_len(st->buf[0]);
        if (need == 0u) {
            return false;
        }
        while (st->len < need && pos < n) {
            st->buf[st->len++] = data[pos++];
        }
        if (st->len < need) {
            return true;
        }
        uint32_t cp = 0u;
        if (ikb_utf8_decode_one(st->buf, need, &cp) != need) {
            return false;
        }
        st->len = 0u;
    }
    while (pos < n) {
        size_t rem = n - pos;
        size_t need = ikb_utf8_lead_expected_len(data[pos]);
        if (need == 0u) {
            return false;
        }
        if (rem < need) {
            for (size_t k = 0u; k < rem; k++) {
                st->buf[k] = data[pos + k];
            }
            st->len = (uint8_t)rem;
            return true;
        }
        uint32_t cp = 0u;
        if (ikb_utf8_decode_one(data + pos, need, &cp) != need) {
            return false;
        }
        pos += need;
    }
    return true;
}

static inline bool ikb_utf8_stream_finish(const ikb_utf8_stream_t *st) {
    return st->len == 0u;
}

/* Given the prefix buf[0..cap) (where cap <= total_len) of a valid UTF-8 string,
 * returns the largest prefix length <= cap that ends on a complete UTF-8 codepoint. */
static inline uint16_t ikb_utf8_truncate_prefix(const uint8_t *buf, uint16_t cap) {
    if (cap == 0u) {
        return 0u;
    }
    uint16_t i = (uint16_t)(cap - 1u);
    uint16_t steps = 0u;
    while (i > 0u && (buf[i] & 0xC0u) == 0x80u && steps < 3u) {
        i--;
        steps++;
    }
    size_t need = ikb_utf8_lead_expected_len(buf[i]);
    if (need == 0u || (size_t)i + need > (size_t)cap) {
        return i;
    }
    return cap;
}

/* Shared internal native/cover/chapter image decode helper */
ikb_err_t ikb_decode_native_blob_io(const ikb_io_t *io,
                                    uint64_t blob_offset, uint32_t data_size,
                                    uint16_t enc_w, uint16_t enc_h, uint16_t src_stride,
                                    ikb_pixel_fmt_t src_fmt, ikb_codec_t codec,
                                    uint32_t raw_size,
                                    const ikb_alloc_t *scratch_alloc,
                                    ikb_pixel_fmt_t target_fmt, ikb_dither_t dither,
                                    void *out_pixels, size_t out_cap);

#endif /* IKB_INTERNAL_H */
