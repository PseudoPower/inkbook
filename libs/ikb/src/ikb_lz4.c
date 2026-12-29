#include "ikb_internal.h"

#define LZ4_MIN_MATCH     4u
#define LZ4_LAST_LITERALS 5u
#define LZ4_MF_LIMIT      12u
#define LZ4_MIN_INPUT_LEN 13u
#define LZ4_MAX_DISTANCE  65535u

ikb_err_t ikb_lz4_decode(const uint8_t *src, size_t src_len,
                         uint8_t *dst, size_t raw_size) {
    if (raw_size == 0u) {
        return (src_len == 0u) ? IKB_OK : IKB_ERR_FORMAT;
    }
    if (src == NULL || dst == NULL || src_len == 0u) {
        return (src == NULL || dst == NULL) ? IKB_ERR_INVALID_ARG : IKB_ERR_FORMAT;
    }

    const uint8_t *ip = src;
    const uint8_t *const src_end = src + src_len;
    uint8_t *op = dst;
    uint8_t *const dst_end = dst + raw_size;

    for (;;) {
        if (ip >= src_end) {
            return IKB_ERR_FORMAT;
        }
        uint8_t token = *ip++;

        /* 1. Literal length + overflow-checked extension bytes */
        size_t lit_len = (size_t)(token >> 4);
        if (lit_len == 15u) {
            uint8_t b = 0u;
            do {
                if (ip >= src_end) {
                    return IKB_ERR_FORMAT;
                }
                b = *ip++;
                size_t dst_rem = (size_t)(dst_end - op);
                if (lit_len > dst_rem || (size_t)b > dst_rem - lit_len) {
                    return IKB_ERR_FORMAT;
                }
                lit_len += (size_t)b;
            } while (b == 255u);
        }

        if (lit_len > (size_t)(src_end - ip) || lit_len > (size_t)(dst_end - op)) {
            return IKB_ERR_FORMAT;
        }
        if (lit_len > 0u) {
            memcpy(op, ip, lit_len);
            ip += lit_len;
            op += lit_len;
        }

        /* Last sequence MUST end after literals (no offset/match) */
        if (ip == src_end) {
            break;
        }

        /* 2. 16-bit little-endian back-reference offset */
        if ((size_t)(src_end - ip) < 2u) {
            return IKB_ERR_FORMAT;
        }
        uint16_t offset = rd_u16_le(ip);
        ip += 2;

        size_t produced = (size_t)(op - dst);
        if (offset == 0u || (size_t)offset > produced) {
            return IKB_ERR_FORMAT;
        }

        /* 3. Match length + overflow-checked extension bytes */
        size_t match_len = (size_t)(token & 0x0Fu) + LZ4_MIN_MATCH;
        if ((token & 0x0Fu) == 15u) {
            uint8_t b = 0u;
            do {
                if (ip >= src_end) {
                    return IKB_ERR_FORMAT;
                }
                b = *ip++;
                size_t dst_rem = (size_t)(dst_end - op);
                if (match_len > dst_rem || (size_t)b > dst_rem - match_len) {
                    return IKB_ERR_FORMAT;
                }
                match_len += (size_t)b;
            } while (b == 255u);
        }

        if (match_len > (size_t)(dst_end - op)) {
            return IKB_ERR_FORMAT;
        }

        /* 4. Overlap-safe byte-by-byte match copy */
        const uint8_t *ref = op - offset;
        for (size_t k = 0u; k < match_len; k++) {
            op[k] = ref[k];
        }
        op += match_len;
    }

    if (op != dst_end) {
        return IKB_ERR_FORMAT;
    }
    return IKB_OK;
}

static inline uint32_t lz4_hash4(uint32_t seq) {
    return (uint32_t)((seq * 2654435761u) >> (32u - IKB_LZ4_HASH_LOG));
}

static size_t lz4_ext_bytes_needed(size_t extra_len) {
    /* Number of extension bytes when length_field >= 15 (extra_len = len - 15) */
    return (extra_len / 255u) + 1u;
}

ikb_err_t ikb_lz4_encode_with_scratch(const uint8_t *src, size_t raw_size,
                                      uint8_t *dst, size_t dst_cap,
                                      void *scratch_16k, size_t *out_len) {
    if (out_len == NULL || src == NULL || dst == NULL || scratch_16k == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    *out_len = 0u;

    /* design.md §3.3: raw_size < 13 or compressed_size >= raw_size MUST fallback to RAW */
    if (raw_size < LZ4_MIN_INPUT_LEN) {
        return IKB_ERR_ABORTED;
    }
    if (raw_size > (size_t)UINT32_MAX) {
        return IKB_ERR_LIMIT;
    }

    size_t max_out = raw_size - 1u;
    if (dst_cap < max_out) {
        max_out = dst_cap;
    }
    if (max_out == 0u) {
        return IKB_ERR_ABORTED;
    }

    uint32_t *const htab = (uint32_t *)scratch_16k;
    memset(htab, 0, IKB_LZ4_SCRATCH_SIZE);

    const uint8_t *const src_end     = src + raw_size;
    const uint8_t *const match_limit = src_end - LZ4_LAST_LITERALS;
    const uint8_t *const mf_limit    = src_end - LZ4_MF_LIMIT;

    uint8_t *op = dst;
    uint8_t *const op_limit = dst + max_out;

    const uint8_t *anchor = src;
    const uint8_t *ip = src;

    /* Seed position 0 into hash table and start searching from ip = src + 1 */
    htab[lz4_hash4(rd_u32_le(ip))] = 0u;
    ip++;

    uint32_t forward_h = lz4_hash4(rd_u32_le(ip));

    for (;;) {
        const uint8_t *ref = NULL;
        uint32_t step = 1u;
        uint32_t search_match_nb = 1u << 5;

        /* Find next 4-byte match starting at ip <= mf_limit (>= 12 B from end) */
        const uint8_t *next_ip = ip;
        do {
            uint32_t h = forward_h;
            ip = next_ip;
            next_ip = ip + step;
            step = (search_match_nb++) >> 5;

            if (ip > mf_limit) {
                goto emit_last_literals;
            }

            uint32_t ref_idx = htab[h];
            ref = src + ref_idx;
            htab[h] = (uint32_t)(ip - src);

            if (next_ip <= mf_limit) {
                forward_h = lz4_hash4(rd_u32_le(next_ip));
            }
        } while ((size_t)(ip - ref) == 0u
              || (size_t)(ip - ref) > LZ4_MAX_DISTANCE
              || rd_u32_le(ref) != rd_u32_le(ip));

        /* Extend backward if possible while keeping offset unchanged */
        while (ip > anchor && ref > src && ip[-1] == ref[-1]) {
            ip--;
            ref--;
        }

        /* Compute literal length & match length (clamped at match_limit = src_end - 5) */
        size_t lit_len = (size_t)(ip - anchor);
        size_t match_len = LZ4_MIN_MATCH;
        while (ip + match_len < match_limit && ref[match_len] == ip[match_len]) {
            match_len++;
        }

        size_t match_extra = match_len - LZ4_MIN_MATCH;
        size_t lit_ext_cnt   = (lit_len >= 15u) ? lz4_ext_bytes_needed(lit_len - 15u) : 0u;
        size_t match_ext_cnt = (match_extra >= 15u) ? lz4_ext_bytes_needed(match_extra - 15u) : 0u;

        /* Total sequence size: 1 (token) + lit_ext + lit_len + 2 (offset) + match_ext */
        size_t seq_bytes = 1u + lit_ext_cnt + lit_len + 2u + match_ext_cnt;
        if (seq_bytes > (size_t)(op_limit - op)) {
            return IKB_ERR_ABORTED;
        }

        uint8_t lit_tok   = (lit_len >= 15u) ? 15u : (uint8_t)lit_len;
        uint8_t match_tok = (match_extra >= 15u) ? 15u : (uint8_t)match_extra;
        *op++ = (uint8_t)((lit_tok << 4) | match_tok);

        if (lit_len >= 15u) {
            size_t rem = lit_len - 15u;
            while (rem >= 255u) {
                *op++ = 255u;
                rem -= 255u;
            }
            *op++ = (uint8_t)rem;
        }

        if (lit_len > 0u) {
            memcpy(op, anchor, lit_len);
            op += lit_len;
        }

        uint16_t offset = (uint16_t)(ip - ref);
        wr_u16_le(op, offset);
        op += 2;

        if (match_extra >= 15u) {
            size_t rem = match_extra - 15u;
            while (rem >= 255u) {
                *op++ = 255u;
                rem -= 255u;
            }
            *op++ = (uint8_t)rem;
        }

        /* Advance past match and update hash table near end of match */
        ip += match_len;
        anchor = ip;

        if (ip > mf_limit) {
            break;
        }

        htab[lz4_hash4(rd_u32_le(ip - 2))] = (uint32_t)((ip - 2) - src);

        uint32_t h = lz4_hash4(rd_u32_le(ip));
        ref = src + htab[h];
        htab[h] = (uint32_t)(ip - src);

        if ((size_t)(ip - ref) > 0u
            && (size_t)(ip - ref) <= LZ4_MAX_DISTANCE
            && rd_u32_le(ref) == rd_u32_le(ip)) {
            /* Immediate match at anchor (`lit_len == 0`) */
            size_t mlen = LZ4_MIN_MATCH;
            while (ip + mlen < match_limit && ref[mlen] == ip[mlen]) {
                mlen++;
            }
            size_t mextra = mlen - LZ4_MIN_MATCH;
            size_t mext_cnt = (mextra >= 15u) ? lz4_ext_bytes_needed(mextra - 15u) : 0u;
            size_t sbytes = 1u + 2u + mext_cnt;
            if (sbytes > (size_t)(op_limit - op)) {
                return IKB_ERR_ABORTED;
            }
            *op++ = (mextra >= 15u) ? 15u : (uint8_t)mextra;
            wr_u16_le(op, (uint16_t)(ip - ref));
            op += 2;
            if (mextra >= 15u) {
                size_t rem = mextra - 15u;
                while (rem >= 255u) {
                    *op++ = 255u;
                    rem -= 255u;
                }
                *op++ = (uint8_t)rem;
            }
            ip += mlen;
            anchor = ip;
            if (ip > mf_limit) {
                break;
            }
            htab[lz4_hash4(rd_u32_le(ip - 2))] = (uint32_t)((ip - 2) - src);
            htab[lz4_hash4(rd_u32_le(ip))] = (uint32_t)(ip - src);
        }

        ip++;
        if (ip > mf_limit) {
            break;
        }
        forward_h = lz4_hash4(rd_u32_le(ip));
    }

emit_last_literals:
    {
        /* Final sequence: always >= 5 literal bytes, no offset/match */
        size_t last_run = (size_t)(src_end - anchor);
        size_t ext_cnt = (last_run >= 15u) ? lz4_ext_bytes_needed(last_run - 15u) : 0u;
        if (1u + ext_cnt + last_run > (size_t)(op_limit - op)) {
            return IKB_ERR_ABORTED;
        }
        *op++ = (last_run >= 15u) ? (uint8_t)(15u << 4) : (uint8_t)(last_run << 4);
        if (last_run >= 15u) {
            size_t rem = last_run - 15u;
            while (rem >= 255u) {
                *op++ = 255u;
                rem -= 255u;
            }
            *op++ = (uint8_t)rem;
        }
        memcpy(op, anchor, last_run);
        op += last_run;
    }

    *out_len = (size_t)(op - dst);
    return IKB_OK;
}

ikb_err_t ikb_lz4_encode(const uint8_t *src, size_t raw_size,
                         uint8_t *dst, size_t dst_cap,
                         const ikb_alloc_t *scratch_alloc, size_t *out_len) {
    if (out_len == NULL || src == NULL || dst == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    *out_len = 0u;
    if (raw_size < LZ4_MIN_INPUT_LEN) {
        return IKB_ERR_ABORTED;
    }
    if (scratch_alloc == NULL || scratch_alloc->alloc == NULL || scratch_alloc->free == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    void *scratch = scratch_alloc->alloc(scratch_alloc->ctx, IKB_LZ4_SCRATCH_SIZE);
    if (scratch == NULL) {
        return IKB_ERR_NOMEM;
    }
    ikb_err_t err = ikb_lz4_encode_with_scratch(src, raw_size, dst, dst_cap, scratch, out_len);
    scratch_alloc->free(scratch_alloc->ctx, scratch);
    return err;
}
