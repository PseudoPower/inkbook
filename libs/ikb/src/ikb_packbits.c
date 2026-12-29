#include "ikb_internal.h"

size_t ikb_packbits_compress_bound(uint32_t stride, uint32_t rows) {
    if (stride == 0u || rows == 0u) {
        return 0u;
    }
    uint64_t row_bound = (uint64_t)stride + (((uint64_t)stride + 127ull) / 128ull);
    uint64_t total = 0ull;
    if (!ikb_mul_u64(row_bound, (uint64_t)rows, &total) || total > (uint64_t)SIZE_MAX) {
        return 0u;
    }
    return (size_t)total;
}

ikb_err_t ikb_packbits_encode_row(const uint8_t *src, size_t stride,
                                  uint8_t *dst, size_t dst_cap, size_t *out_len) {
    if (out_len == NULL || (stride > 0u && (src == NULL || dst == NULL))) {
        return IKB_ERR_INVALID_ARG;
    }

    size_t i = 0u;
    size_t op = 0u;

    while (i < stride) {
        /* Check if a repeat run starts at i.
         * At the start of a segment, a 2-byte repeat costs 2 bytes (same as 2 literals);
         * breaking a literal run requires >= 3 identical bytes to save space. */
        size_t run = 1u;
        while (i + run < stride && run < 128u && src[i + run] == src[i]) {
            run++;
        }

        if (run >= 2u) {
            if (dst_cap - op < 2u) {
                return IKB_ERR_LIMIT;
            }
            /* c = 1 - run in [-127..-1] -> two's complement (uint8_t)(257 - run) */
            dst[op++] = (uint8_t)(257u - run);
            dst[op++] = src[i];
            i += run;
            continue;
        }

        /* Accumulate literal run up to 128 bytes, stopping before any >= 3-byte repeat run
         * (or a trailing 2-byte repeat run at end of row when lit_len > 0 doesn't save, so >= 3). */
        size_t lit_start = i;
        size_t lit_len = 0u;
        while (i < stride && lit_len < 128u) {
            if (i + 2u < stride && src[i] == src[i + 1u] && src[i] == src[i + 2u]) {
                break;
            }
            i++;
            lit_len++;
        }

        if (dst_cap - op < 1u + lit_len) {
            return IKB_ERR_LIMIT;
        }
        dst[op++] = (uint8_t)(lit_len - 1u);
        memcpy(dst + op, src + lit_start, lit_len);
        op += lit_len;
    }

    *out_len = op;
    return IKB_OK;
}

ikb_err_t ikb_packbits_encode(const uint8_t *src, uint32_t stride, uint32_t rows,
                              uint8_t *dst, size_t dst_cap, size_t *out_len) {
    if (out_len == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (stride == 0u || rows == 0u) {
        *out_len = 0u;
        return IKB_OK;
    }
    if (src == NULL || dst == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    size_t total_out = 0u;
    for (uint32_t r = 0u; r < rows; r++) {
        size_t row_out = 0u;
        ikb_err_t err = ikb_packbits_encode_row(
            src + (size_t)r * (size_t)stride,
            (size_t)stride,
            dst + total_out,
            dst_cap - total_out,
            &row_out
        );
        if (err != IKB_OK) {
            return err;
        }
        total_out += row_out;
    }

    *out_len = total_out;
    return IKB_OK;
}

ikb_err_t ikb_packbits_decode_row(const uint8_t *src, size_t src_len,
                                  size_t *inout_src_pos,
                                  uint8_t *dst_row, size_t stride) {
    if (inout_src_pos == NULL || (stride > 0u && (src == NULL || dst_row == NULL))) {
        return IKB_ERR_INVALID_ARG;
    }

    size_t ip = *inout_src_pos;
    size_t op = 0u;

    while (op < stride) {
        if (ip >= src_len) {
            return IKB_ERR_FORMAT;
        }
        uint8_t ctrl = src[ip++];
        if (ctrl == 0x80u) {
            /* c == -128: NO-OP */
            continue;
        }
        if (ctrl < 0x80u) {
            /* Literal run: ctrl + 1 bytes (1..128) */
            size_t n = (size_t)ctrl + 1u;
            if (n > stride - op || n > src_len - ip) {
                return IKB_ERR_FORMAT;
            }
            memcpy(dst_row + op, src + ip, n);
            ip += n;
            op += n;
        } else {
            /* Repeat run: 257 - ctrl bytes (2..128) */
            size_t n = 257u - (size_t)ctrl;
            if (ip >= src_len || n > stride - op) {
                return IKB_ERR_FORMAT;
            }
            uint8_t val = src[ip++];
            memset(dst_row + op, (int)val, n);
            op += n;
        }
    }

    *inout_src_pos = ip;
    return IKB_OK;
}

ikb_err_t ikb_packbits_decode(const uint8_t *src, size_t src_len,
                              uint8_t *dst, uint32_t stride, uint32_t rows) {
    if (stride == 0u || rows == 0u) {
        return (src_len == 0u) ? IKB_OK : IKB_ERR_FORMAT;
    }
    if (src == NULL || dst == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    size_t src_pos = 0u;
    for (uint32_t r = 0u; r < rows; r++) {
        ikb_err_t err = ikb_packbits_decode_row(
            src, src_len, &src_pos,
            dst + (size_t)r * (size_t)stride,
            (size_t)stride
        );
        if (err != IKB_OK) {
            return err;
        }
    }

    /* Skip any trailing 0x80 NO-OP bytes; reject unconsumed non-NO-OP data */
    while (src_pos < src_len && src[src_pos] == 0x80u) {
        src_pos++;
    }
    if (src_pos != src_len) {
        return IKB_ERR_FORMAT;
    }
    return IKB_OK;
}

void ikb_packbits_stream_init(ikb_packbits_stream_t *st, const ikb_io_t *io,
                              uint64_t start_offset, uint32_t data_size) {
    if (st == NULL || io == NULL) {
        return;
    }
    st->io         = *io;
    st->cur_offset = start_offset;
    st->end_offset = start_offset + (uint64_t)data_size;
    st->buf_pos    = 0u;
    st->buf_len    = 0u;
}

static ikb_err_t packbits_stream_getc(ikb_packbits_stream_t *st, uint8_t *out_byte) {
    if (st->buf_pos >= st->buf_len) {
        if (st->cur_offset >= st->end_offset) {
            return IKB_ERR_FORMAT;
        }
        uint64_t rem = st->end_offset - st->cur_offset;
        size_t chunk = (rem < sizeof(st->buf)) ? (size_t)rem : sizeof(st->buf);
        ikb_err_t err = st->io.read_at(st->io.ctx, st->cur_offset, st->buf, chunk);
        if (err != IKB_OK) {
            return err;
        }
        st->cur_offset += (uint64_t)chunk;
        st->buf_pos = 0u;
        st->buf_len = (uint8_t)chunk;
    }
    *out_byte = st->buf[st->buf_pos++];
    return IKB_OK;
}

static ikb_err_t packbits_stream_read_bytes(ikb_packbits_stream_t *st, uint8_t *dst, size_t n) {
    size_t copied = 0u;
    while (copied < n) {
        size_t avail = (size_t)(st->buf_len - st->buf_pos);
        if (avail > 0u) {
            size_t take = (n - copied < avail) ? (n - copied) : avail;
            memcpy(dst + copied, st->buf + st->buf_pos, take);
            st->buf_pos = (uint8_t)(st->buf_pos + (uint8_t)take);
            copied += take;
        } else {
            uint64_t rem_file = st->end_offset - st->cur_offset;
            size_t need = n - copied;
            if ((uint64_t)need > rem_file) {
                return IKB_ERR_FORMAT;
            }
            if (need >= sizeof(st->buf)) {
                ikb_err_t err = st->io.read_at(st->io.ctx, st->cur_offset, dst + copied, need);
                if (err != IKB_OK) {
                    return err;
                }
                st->cur_offset += (uint64_t)need;
                copied += need;
            } else {
                size_t chunk = (rem_file < sizeof(st->buf)) ? (size_t)rem_file : sizeof(st->buf);
                ikb_err_t err = st->io.read_at(st->io.ctx, st->cur_offset, st->buf, chunk);
                if (err != IKB_OK) {
                    return err;
                }
                st->cur_offset += (uint64_t)chunk;
                st->buf_pos = 0u;
                st->buf_len = (uint8_t)chunk;
            }
        }
    }
    return IKB_OK;
}

ikb_err_t ikb_packbits_stream_decode_row(ikb_packbits_stream_t *st,
                                         uint8_t *dst_row, size_t stride) {
    if (st == NULL || st->io.read_at == NULL || (stride > 0u && dst_row == NULL)) {
        return IKB_ERR_INVALID_ARG;
    }

    size_t op = 0u;
    while (op < stride) {
        uint8_t ctrl = 0u;
        ikb_err_t err = packbits_stream_getc(st, &ctrl);
        if (err != IKB_OK) {
            return err;
        }
        if (ctrl == 0x80u) {
            continue;
        }
        if (ctrl < 0x80u) {
            size_t n = (size_t)ctrl + 1u;
            if (n > stride - op) {
                return IKB_ERR_FORMAT;
            }
            err = packbits_stream_read_bytes(st, dst_row + op, n);
            if (err != IKB_OK) {
                return err;
            }
            op += n;
        } else {
            size_t n = 257u - (size_t)ctrl;
            if (n > stride - op) {
                return IKB_ERR_FORMAT;
            }
            uint8_t val = 0u;
            err = packbits_stream_getc(st, &val);
            if (err != IKB_OK) {
                return err;
            }
            memset(dst_row + op, (int)val, n);
            op += n;
        }
    }
    return IKB_OK;
}

ikb_err_t ikb_packbits_stream_finish(ikb_packbits_stream_t *st) {
    if (st == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    while (st->buf_pos < st->buf_len || st->cur_offset < st->end_offset) {
        uint8_t b = 0u;
        ikb_err_t err = packbits_stream_getc(st, &b);
        if (err != IKB_OK) {
            return err;
        }
        if (b != 0x80u) {
            return IKB_ERR_FORMAT;
        }
    }
    return IKB_OK;
}
