#include "ikb_internal.h"

/* 4x4 Bayer ordered threshold matrix (0..15) */
static const uint8_t k_bayer4[4][4] = {
    {  0u,  8u,  2u, 10u },
    { 12u,  4u, 14u,  6u },
    {  3u, 11u,  1u,  9u },
    { 15u,  7u, 13u,  5u }
};

uint32_t ikb_pixel_bpp(ikb_pixel_fmt_t fmt) {
    switch (fmt) {
        case IKB_PIX_I1: return 1u;
        case IKB_PIX_I2: return 2u;
        case IKB_PIX_I4: return 4u;
        case IKB_PIX_L8: return 8u;
        default:         return 0u;
    }
}

bool ikb_pixel_fmt_is_native(ikb_pixel_fmt_t fmt) {
    return ikb_pixel_bpp(fmt) != 0u;
}

ikb_err_t ikb_pixel_calc_stride(ikb_pixel_fmt_t fmt, uint16_t width, uint16_t *out_stride) {
    if (out_stride == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (fmt == IKB_PIX_NONE || fmt == IKB_PIX_JPEG || fmt == IKB_PIX_PNG) {
        *out_stride = 0u;
        return IKB_OK;
    }
    uint32_t bpp = ikb_pixel_bpp(fmt);
    if (bpp == 0u || width == 0u) {
        return IKB_ERR_INVALID_ARG;
    }
    uint32_t s = ((uint32_t)width * bpp + 7u) / 8u;
    *out_stride = (uint16_t)s;
    return IKB_OK;
}

bool ikb_pixel_row_padding_valid(ikb_pixel_fmt_t fmt, const uint8_t *row,
                                 uint16_t width, uint16_t stride) {
    uint32_t bpp = ikb_pixel_bpp(fmt);
    if (bpp == 0u || width == 0u || row == NULL) {
        return false;
    }
    uint32_t expected_stride = ((uint32_t)width * bpp + 7u) / 8u;
    if ((uint32_t)stride != expected_stride) {
        return false;
    }
    uint32_t used_bits = ((uint32_t)width * bpp) & 7u;
    if (used_bits == 0u) {
        return true;
    }
    uint8_t pad_mask = (uint8_t)((1u << (8u - used_bits)) - 1u);
    return (row[stride - 1u] & pad_mask) == 0u;
}

ikb_err_t ikb_pixel_unpack_row_l8(ikb_pixel_fmt_t src_fmt, const uint8_t *src_row,
                                  uint8_t *dst_l8, uint16_t width) {
    if (!ikb_pixel_fmt_is_native(src_fmt) || (width > 0u && (src_row == NULL || dst_l8 == NULL))) {
        return IKB_ERR_INVALID_ARG;
    }
    if (width == 0u) {
        return IKB_OK;
    }

    switch (src_fmt) {
        case IKB_PIX_I1:
            for (uint16_t x = 0u; x < width; x++) {
                uint8_t bit = (uint8_t)((src_row[x >> 3] >> (7u - (x & 7u))) & 1u);
                dst_l8[x] = bit ? 0xFFu : 0x00u;
            }
            break;

        case IKB_PIX_I2:
            for (uint16_t x = 0u; x < width; x++) {
                uint32_t shift = 6u - 2u * ((uint32_t)x & 3u);
                uint8_t v = (uint8_t)((src_row[x >> 2] >> shift) & 0x03u);
                dst_l8[x] = (uint8_t)(v * 85u);
            }
            break;

        case IKB_PIX_I4:
            for (uint16_t x = 0u; x < width; x++) {
                uint8_t b = src_row[x >> 1];
                uint8_t v = ((x & 1u) == 0u) ? (uint8_t)(b >> 4) : (uint8_t)(b & 0x0Fu);
                dst_l8[x] = (uint8_t)((v << 4) | v);
            }
            break;

        case IKB_PIX_L8:
            memcpy(dst_l8, src_row, (size_t)width);
            break;

        default:
            return IKB_ERR_INVALID_ARG;
    }
    return IKB_OK;
}

static inline uint8_t quantize_pixel(uint8_t l8, uint16_t x, uint16_t y,
                                     uint32_t step, ikb_dither_t dither) {
    /* step = 255 (I1, q in 0..1), 85 (I2, q in 0..3), 17 (I4, q in 0..15) */
    if (dither == IKB_DITHER_BAYER4) {
        uint32_t q_lo = (uint32_t)l8 / step;
        uint32_t rem  = (uint32_t)l8 % step;
        if (rem == 0u) {
            return (uint8_t)q_lo;
        }
        uint32_t b = (uint32_t)k_bayer4[y & 3u][x & 3u];
        uint32_t inc = (rem * 32u > (2u * b + 1u) * step) ? 1u : 0u;
        return (uint8_t)(q_lo + inc);
    }
    return (uint8_t)(((uint32_t)l8 + (step / 2u)) / step);
}

static void pack_quantized_row_from_l8(const uint8_t *src_l8, uint8_t *dst_row,
                                       uint16_t width, uint16_t x_offset, uint16_t y,
                                       ikb_pixel_fmt_t dst_fmt, ikb_dither_t dither) {
    uint32_t bpp = ikb_pixel_bpp(dst_fmt);
    size_t dst_bytes = ((size_t)width * (size_t)bpp + 7u) / 8u;

    if (dst_fmt == IKB_PIX_L8) {
        memcpy(dst_row, src_l8, (size_t)width);
        return;
    }

    memset(dst_row, 0, dst_bytes); /* guarantees trailing unused bits are 0 */

    if (dst_fmt == IKB_PIX_I4) {
        for (uint16_t x = 0u; x < width; x++) {
            uint8_t q = quantize_pixel(src_l8[x], (uint16_t)(x_offset + x), y, 17u, dither);
            if ((x & 1u) == 0u) {
                dst_row[x >> 1] |= (uint8_t)(q << 4);
            } else {
                dst_row[x >> 1] |= (uint8_t)(q & 0x0Fu);
            }
        }
    } else if (dst_fmt == IKB_PIX_I2) {
        for (uint16_t x = 0u; x < width; x++) {
            uint8_t q = quantize_pixel(src_l8[x], (uint16_t)(x_offset + x), y, 85u, dither);
            uint32_t shift = 6u - 2u * ((uint32_t)x & 3u);
            dst_row[x >> 2] |= (uint8_t)((q & 0x03u) << shift);
        }
    } else if (dst_fmt == IKB_PIX_I1) {
        for (uint16_t x = 0u; x < width; x++) {
            uint8_t q = quantize_pixel(src_l8[x], (uint16_t)(x_offset + x), y, 255u, dither);
            if (q != 0u) {
                dst_row[x >> 3] |= (uint8_t)(1u << (7u - (x & 7u)));
            }
        }
    }
}

ikb_err_t ikb_pixel_pack_row_l8(const uint8_t *src_l8, uint8_t *dst_row,
                                uint16_t width, uint16_t y,
                                ikb_pixel_fmt_t dst_fmt, ikb_dither_t dither) {
    if (!ikb_pixel_fmt_is_native(dst_fmt) || dither == IKB_DITHER_FS) {
        return IKB_ERR_INVALID_ARG;
    }
    if (dither != IKB_DITHER_NONE && dither != IKB_DITHER_BAYER4) {
        return IKB_ERR_INVALID_ARG;
    }
    if (width == 0u) {
        return IKB_OK;
    }
    if (src_l8 == NULL || dst_row == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    pack_quantized_row_from_l8(src_l8, dst_row, width, 0u, y, dst_fmt, dither);
    return IKB_OK;
}

/* Convert one row using 64-pixel stack tiles (64 px is byte-aligned in I1/I2/I4/L8
 * and 4-px aligned for Bayer4; stack usage: 64 B!) */
static void convert_row_tiled(const uint8_t *src_row, ikb_pixel_fmt_t src_fmt,
                              uint8_t *dst_row, ikb_pixel_fmt_t dst_fmt,
                              uint16_t width, uint16_t y, ikb_dither_t dither) {
    uint8_t l8_tile[64];
    uint32_t src_bpp = ikb_pixel_bpp(src_fmt);
    uint32_t dst_bpp = ikb_pixel_bpp(dst_fmt);

    uint16_t x = 0u;
    while (x < width) {
        uint16_t tw = (uint16_t)((width - x > 64u) ? 64u : (width - x));
        size_t src_byte_off = ((size_t)x * (size_t)src_bpp) / 8u;
        size_t dst_byte_off = ((size_t)x * (size_t)dst_bpp) / 8u;

        (void)ikb_pixel_unpack_row_l8(src_fmt, src_row + src_byte_off, l8_tile, tw);
        pack_quantized_row_from_l8(l8_tile, dst_row + dst_byte_off, tw, x, y, dst_fmt, dither);
        x = (uint16_t)(x + tw);
    }
}

static ikb_err_t convert_floyd_steinberg(const uint8_t *src, uint16_t src_stride, ikb_pixel_fmt_t src_fmt,
                                         uint8_t *dst, uint16_t dst_stride, ikb_pixel_fmt_t dst_fmt,
                                         uint16_t width, uint16_t height,
                                         const ikb_alloc_t *scratch_alloc) {
    if (scratch_alloc == NULL || scratch_alloc->alloc == NULL || scratch_alloc->free == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    /* Two rows of int16_t error accumulators with 1-px guard border on left and right,
     * plus an optional width-byte L8 unpack row if src_fmt != IKB_PIX_L8. */
    size_t row_slots = (size_t)width + 2u;
    size_t err_bytes = 0u;
    if (!ikb_mul_size(row_slots, 2u * sizeof(int16_t), &err_bytes)) {
        return IKB_ERR_LIMIT;
    }
    size_t total_scratch = err_bytes;
    if (src_fmt != IKB_PIX_L8) {
        if (!ikb_add_size(total_scratch, (size_t)width, &total_scratch)) {
            return IKB_ERR_LIMIT;
        }
    }

    void *scratch = scratch_alloc->alloc(scratch_alloc->ctx, total_scratch);
    if (scratch == NULL) {
        return IKB_ERR_NOMEM;
    }
    memset(scratch, 0, err_bytes);

    int16_t *err_cur  = (int16_t *)scratch;
    int16_t *err_next = err_cur + row_slots;
    uint8_t *tmp_l8   = (src_fmt != IKB_PIX_L8) ? ((uint8_t *)scratch + err_bytes) : NULL;

    uint32_t step = (dst_fmt == IKB_PIX_I4) ? 17u : ((dst_fmt == IKB_PIX_I2) ? 85u : 255u);
    uint32_t dst_bpp = ikb_pixel_bpp(dst_fmt);
    size_t row_packed_bytes = ((size_t)width * (size_t)dst_bpp + 7u) / 8u;

    for (uint16_t y = 0u; y < height; y++) {
        const uint8_t *src_row = src + (size_t)y * (size_t)src_stride;
        const uint8_t *l8_row  = src_row;
        if (src_fmt != IKB_PIX_L8) {
            (void)ikb_pixel_unpack_row_l8(src_fmt, src_row, tmp_l8, width);
            l8_row = tmp_l8;
        }

        uint8_t *dst_row = dst + (size_t)y * (size_t)dst_stride;
        memset(dst_row, 0, row_packed_bytes);
        memset(err_next, 0, row_slots * sizeof(int16_t));

        for (uint16_t x = 0u; x < width; x++) {
            int32_t val = (int32_t)l8_row[x] + (int32_t)err_cur[(size_t)x + 1u];
            if (val < 0) {
                val = 0;
            } else if (val > 255) {
                val = 255;
            }

            uint32_t q = ((uint32_t)val + (step / 2u)) / step;
            int32_t recon = (int32_t)(q * step);
            int32_t err = val - recon;

            if (dst_fmt == IKB_PIX_I4) {
                if ((x & 1u) == 0u) {
                    dst_row[x >> 1] |= (uint8_t)(q << 4);
                } else {
                    dst_row[x >> 1] |= (uint8_t)(q & 0x0Fu);
                }
            } else if (dst_fmt == IKB_PIX_I2) {
                uint32_t shift = 6u - 2u * ((uint32_t)x & 3u);
                dst_row[x >> 2] |= (uint8_t)((q & 0x03u) << shift);
            } else {
                if (q != 0u) {
                    dst_row[x >> 3] |= (uint8_t)(1u << (7u - (x & 7u)));
                }
            }

            /* Standard [7, 3, 5, 1] / 16 diffusion with exact remainder */
            int32_t e7 = (err * 7) / 16;
            int32_t e3 = (err * 3) / 16;
            int32_t e5 = (err * 5) / 16;
            int32_t e1 = err - e7 - e3 - e5;

            err_cur[(size_t)x + 2u]  = (int16_t)(err_cur[(size_t)x + 2u]  + (int16_t)e7);
            err_next[(size_t)x]      = (int16_t)(err_next[(size_t)x]      + (int16_t)e3);
            err_next[(size_t)x + 1u] = (int16_t)(err_next[(size_t)x + 1u] + (int16_t)e5);
            err_next[(size_t)x + 2u] = (int16_t)(err_next[(size_t)x + 2u] + (int16_t)e1);
        }

        int16_t *swap = err_cur;
        err_cur  = err_next;
        err_next = swap;
    }

    scratch_alloc->free(scratch_alloc->ctx, scratch);
    return IKB_OK;
}

ikb_err_t ikb_pixel_convert(const uint8_t *src, uint16_t src_stride, ikb_pixel_fmt_t src_fmt,
                            uint8_t *dst, uint16_t dst_stride, ikb_pixel_fmt_t dst_fmt,
                            uint16_t width, uint16_t height,
                            ikb_dither_t dither, const ikb_alloc_t *scratch_alloc) {
    if (!ikb_pixel_fmt_is_native(src_fmt) || !ikb_pixel_fmt_is_native(dst_fmt)) {
        return IKB_ERR_INVALID_ARG;
    }
    if (dither != IKB_DITHER_NONE && dither != IKB_DITHER_BAYER4 && dither != IKB_DITHER_FS) {
        return IKB_ERR_INVALID_ARG;
    }
    if (width == 0u || height == 0u) {
        return IKB_OK;
    }
    if (src == NULL || dst == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    uint16_t min_src_stride = 0u;
    uint16_t min_dst_stride = 0u;
    (void)ikb_pixel_calc_stride(src_fmt, width, &min_src_stride);
    (void)ikb_pixel_calc_stride(dst_fmt, width, &min_dst_stride);
    if (src_stride < min_src_stride || dst_stride < min_dst_stride) {
        return IKB_ERR_INVALID_ARG;
    }

    uint32_t src_bpp = ikb_pixel_bpp(src_fmt);
    uint32_t dst_bpp = ikb_pixel_bpp(dst_fmt);

    if (src_fmt == dst_fmt) {
        for (uint16_t y = 0u; y < height; y++) {
            const uint8_t *sr = src + (size_t)y * (size_t)src_stride;
            uint8_t *dr = dst + (size_t)y * (size_t)dst_stride;
            memcpy(dr, sr, (size_t)min_src_stride);
            /* Ensure any trailing unused bits in dst are masked to 0 */
            uint32_t used_bits = ((uint32_t)width * dst_bpp) & 7u;
            if (used_bits != 0u) {
                uint8_t mask = (uint8_t)~((1u << (8u - used_bits)) - 1u);
                dr[min_dst_stride - 1u] &= mask;
            }
        }
        return IKB_OK;
    }

    if (dither == IKB_DITHER_FS && dst_bpp < src_bpp) {
        return convert_floyd_steinberg(
            src, src_stride, src_fmt,
            dst, dst_stride, dst_fmt,
            width, height, scratch_alloc
        );
    }

    ikb_dither_t eff_dither = (dst_bpp < src_bpp) ? dither : IKB_DITHER_NONE;
    for (uint16_t y = 0u; y < height; y++) {
        convert_row_tiled(
            src + (size_t)y * (size_t)src_stride, src_fmt,
            dst + (size_t)y * (size_t)dst_stride, dst_fmt,
            width, y, eff_dither
        );
    }
    return IKB_OK;
}

ikb_err_t ikb_pixel_scale_bilinear_l8(const uint8_t *src, uint16_t src_w, uint16_t src_h, uint16_t src_stride,
                                      uint8_t *dst, uint16_t dst_w, uint16_t dst_h, uint16_t dst_stride) {
    if (src == NULL || dst == NULL || src_w == 0u || src_h == 0u || dst_w == 0u || dst_h == 0u) {
        return IKB_ERR_INVALID_ARG;
    }
    if (src_stride < src_w || dst_stride < dst_w) {
        return IKB_ERR_INVALID_ARG;
    }

    const int64_t max_sx = ((int64_t)src_w - 1) * 256;
    const int64_t max_sy = ((int64_t)src_h - 1) * 256;

    for (uint16_t dy = 0u; dy < dst_h; dy++) {
        /* Center-aligned fixed-point coordinate (8 fractional bits) */
        int64_t sy_fp = (((int64_t)dy * 2 + 1) * (int64_t)src_h * 128) / (int64_t)dst_h - 128;
        if (sy_fp < 0) sy_fp = 0;
        if (sy_fp > max_sy) sy_fp = max_sy;

        uint32_t y0 = (uint32_t)(sy_fp >> 8);
        uint32_t fy = (uint32_t)(sy_fp & 0xFF);
        uint32_t y1 = (y0 + 1u < (uint32_t)src_h) ? (y0 + 1u) : y0;

        const uint8_t *row0 = src + (size_t)y0 * (size_t)src_stride;
        const uint8_t *row1 = src + (size_t)y1 * (size_t)src_stride;
        uint8_t *drow = dst + (size_t)dy * (size_t)dst_stride;

        for (uint16_t dx = 0u; dx < dst_w; dx++) {
            int64_t sx_fp = (((int64_t)dx * 2 + 1) * (int64_t)src_w * 128) / (int64_t)dst_w - 128;
            if (sx_fp < 0) sx_fp = 0;
            if (sx_fp > max_sx) sx_fp = max_sx;

            uint32_t x0 = (uint32_t)(sx_fp >> 8);
            uint32_t fx = (uint32_t)(sx_fp & 0xFF);
            uint32_t x1 = (x0 + 1u < (uint32_t)src_w) ? (x0 + 1u) : x0;

            uint32_t w00 = (256u - fx) * (256u - fy);
            uint32_t w10 = fx * (256u - fy);
            uint32_t w01 = (256u - fx) * fy;
            uint32_t w11 = fx * fy;

            uint32_t acc = w00 * (uint32_t)row0[x0]
                         + w10 * (uint32_t)row0[x1]
                         + w01 * (uint32_t)row1[x0]
                         + w11 * (uint32_t)row1[x1];
            drow[dx] = (uint8_t)((acc + 32768u) >> 16);
        }
    }
    return IKB_OK;
}

ikb_err_t ikb_pixel_scale_box_l8(const uint8_t *src, uint16_t src_w, uint16_t src_h, uint16_t src_stride,
                                 uint8_t *dst, uint16_t dst_w, uint16_t dst_h, uint16_t dst_stride) {
    if (src == NULL || dst == NULL || src_w == 0u || src_h == 0u || dst_w == 0u || dst_h == 0u) {
        return IKB_ERR_INVALID_ARG;
    }
    if (src_stride < src_w || dst_stride < dst_w) {
        return IKB_ERR_INVALID_ARG;
    }

    /* Exact rational box-area filter in scaled coordinate grid of (src_w * dst_w) x (src_h * dst_h):
     * Each source pixel [sx, sx+1) spans [sx * dst_w, (sx+1) * dst_w);
     * Each dest pixel [dx, dx+1) spans [dx * src_w, (dx+1) * src_w), area = src_w * src_h. */
    const uint64_t area = (uint64_t)src_w * (uint64_t)src_h;
    const uint64_t half_area = area / 2ull;

    for (uint16_t dy = 0u; dy < dst_h; dy++) {
        uint64_t gy0 = (uint64_t)dy * (uint64_t)src_h;
        uint64_t gy1 = gy0 + (uint64_t)src_h;
        uint32_t sy_start = (uint32_t)(gy0 / (uint64_t)dst_h);
        uint32_t sy_end   = (uint32_t)((gy1 - 1ull) / (uint64_t)dst_h);

        uint8_t *drow = dst + (size_t)dy * (size_t)dst_stride;

        for (uint16_t dx = 0u; dx < dst_w; dx++) {
            uint64_t gx0 = (uint64_t)dx * (uint64_t)src_w;
            uint64_t gx1 = gx0 + (uint64_t)src_w;
            uint32_t sx_start = (uint32_t)(gx0 / (uint64_t)dst_w);
            uint32_t sx_end   = (uint32_t)((gx1 - 1ull) / (uint64_t)dst_w);

            uint64_t acc = 0ull;
            for (uint32_t sy = sy_start; sy <= sy_end; sy++) {
                uint64_t py0 = (uint64_t)sy * (uint64_t)dst_h;
                uint64_t py1 = py0 + (uint64_t)dst_h;
                uint64_t oy0 = (py0 > gy0) ? py0 : gy0;
                uint64_t oy1 = (py1 < gy1) ? py1 : gy1;
                uint64_t wy  = oy1 - oy0;

                const uint8_t *srow = src + (size_t)sy * (size_t)src_stride;
                uint64_t row_acc = 0ull;
                for (uint32_t sx = sx_start; sx <= sx_end; sx++) {
                    uint64_t px0 = (uint64_t)sx * (uint64_t)dst_w;
                    uint64_t px1 = px0 + (uint64_t)dst_w;
                    uint64_t ox0 = (px0 > gx0) ? px0 : gx0;
                    uint64_t ox1 = (px1 < gx1) ? px1 : gx1;
                    uint64_t wx  = ox1 - ox0;
                    row_acc += wx * (uint64_t)srow[sx];
                }
                acc += wy * row_acc;
            }
            drow[dx] = (uint8_t)((acc + half_area) / area);
        }
    }
    return IKB_OK;
}

static ikb_err_t decode_raw_tiled_noheap(const ikb_io_t *io, uint64_t blob_offset,
                                         uint16_t enc_w, uint16_t enc_h, uint16_t src_stride,
                                         ikb_pixel_fmt_t src_fmt, ikb_pixel_fmt_t target_fmt,
                                         uint16_t dst_stride, ikb_dither_t eff_dither,
                                         uint8_t *dst_bytes) {
    uint8_t src_tile[64];
    uint8_t l8_tile[64];
    uint32_t src_bpp = ikb_pixel_bpp(src_fmt);
    uint32_t dst_bpp = ikb_pixel_bpp(target_fmt);

    for (uint16_t y = 0u; y < enc_h; y++) {
        uint64_t row_off = blob_offset + (uint64_t)y * (uint64_t)src_stride;
        uint8_t *dst_row = dst_bytes + (size_t)y * (size_t)dst_stride;
        uint16_t x = 0u;
        while (x < enc_w) {
            uint16_t tw = (uint16_t)((enc_w - x > 64u) ? 64u : (enc_w - x));
            size_t src_off = ((size_t)x * (size_t)src_bpp) / 8u;
            size_t dst_off = ((size_t)x * (size_t)dst_bpp) / 8u;
            uint16_t tile_bytes = (uint16_t)(((uint32_t)tw * src_bpp + 7u) / 8u);

            ikb_err_t err = io->read_at(io->ctx, row_off + (uint64_t)src_off, src_tile, (size_t)tile_bytes);
            if (err != IKB_OK) {
                return err;
            }
            if (x + tw == enc_w && !ikb_pixel_row_padding_valid(src_fmt, src_tile, tw, tile_bytes)) {
                return IKB_ERR_FORMAT;
            }
            (void)ikb_pixel_unpack_row_l8(src_fmt, src_tile, l8_tile, tw);
            pack_quantized_row_from_l8(l8_tile, dst_row + dst_off, tw, x, y, target_fmt, eff_dither);
            x = (uint16_t)(x + tw);
        }
    }
    return IKB_OK;
}

static ikb_err_t decode_packbits_same_fmt(const ikb_io_t *io, uint64_t blob_offset, uint32_t data_size,
                                          uint16_t enc_w, uint16_t enc_h, uint16_t src_stride,
                                          ikb_pixel_fmt_t src_fmt, uint16_t dst_stride,
                                          uint8_t *dst_bytes) {
    ikb_packbits_stream_t st;
    ikb_packbits_stream_init(&st, io, blob_offset, data_size);
    for (uint16_t y = 0u; y < enc_h; y++) {
        uint8_t *dst_row = dst_bytes + (size_t)y * (size_t)dst_stride;
        ikb_err_t err = ikb_packbits_stream_decode_row(&st, dst_row, (size_t)src_stride);
        if (err != IKB_OK) {
            return err;
        }
        if (!ikb_pixel_row_padding_valid(src_fmt, dst_row, enc_w, src_stride)) {
            return IKB_ERR_FORMAT;
        }
    }
    return ikb_packbits_stream_finish(&st);
}

static ikb_err_t decode_packbits_conv_noheap(const ikb_io_t *io, uint64_t blob_offset, uint32_t data_size,
                                             uint16_t enc_w, uint16_t enc_h, uint16_t src_stride,
                                             ikb_pixel_fmt_t src_fmt, ikb_pixel_fmt_t target_fmt,
                                             uint16_t dst_stride, ikb_dither_t eff_dither,
                                             uint8_t *dst_bytes) {
    ikb_packbits_stream_t st;
    uint8_t row_buf[96];
    ikb_packbits_stream_init(&st, io, blob_offset, data_size);
    for (uint16_t y = 0u; y < enc_h; y++) {
        ikb_err_t err = ikb_packbits_stream_decode_row(&st, row_buf, (size_t)src_stride);
        if (err != IKB_OK) {
            return err;
        }
        if (!ikb_pixel_row_padding_valid(src_fmt, row_buf, enc_w, src_stride)) {
            return IKB_ERR_FORMAT;
        }
        convert_row_tiled(row_buf, src_fmt, dst_bytes + (size_t)y * (size_t)dst_stride, target_fmt, enc_w, y, eff_dither);
    }
    return ikb_packbits_stream_finish(&st);
}

/* Shared internal native blob decoder used by ikc_decode_image and ikb_decode_cover.
 * Caller has ALREADY verified data_crc32 / cover_crc32 and dimensional invariants.
 * Stack usage: < 384 B! */
ikb_err_t ikb_decode_native_blob_io(const ikb_io_t *io,
                                    uint64_t blob_offset, uint32_t data_size,
                                    uint16_t enc_w, uint16_t enc_h, uint16_t src_stride,
                                    ikb_pixel_fmt_t src_fmt, ikb_codec_t codec,
                                    uint32_t raw_size,
                                    const ikb_alloc_t *scratch_alloc,
                                    ikb_pixel_fmt_t target_fmt, ikb_dither_t dither,
                                    void *out_pixels, size_t out_cap) {
    if (io == NULL || io->read_at == NULL || out_pixels == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (!ikb_pixel_fmt_is_native(target_fmt)) {
        return IKB_ERR_INVALID_ARG;
    }
    if (dither != IKB_DITHER_NONE && dither != IKB_DITHER_BAYER4 && dither != IKB_DITHER_FS) {
        return IKB_ERR_INVALID_ARG;
    }

    uint16_t dst_stride = 0u;
    ikb_err_t err = ikb_pixel_calc_stride(target_fmt, enc_w, &dst_stride);
    if (err != IKB_OK) {
        return err;
    }
    uint64_t dst_total = (uint64_t)dst_stride * (uint64_t)enc_h;
    if (dst_total > (uint64_t)SIZE_MAX || out_cap < (size_t)dst_total) {
        return IKB_ERR_INVALID_ARG;
    }

    uint8_t *dst_bytes = (uint8_t *)out_pixels;
    uint32_t src_bpp = ikb_pixel_bpp(src_fmt);
    uint32_t dst_bpp = ikb_pixel_bpp(target_fmt);
    bool need_fs = (dither == IKB_DITHER_FS && dst_bpp < src_bpp);
    ikb_dither_t eff_dither = (dst_bpp < src_bpp) ? dither : IKB_DITHER_NONE;

    /* Fast path 1: RAW codec */
    if (codec == IKB_CODEC_RAW) {
        if (data_size != raw_size) {
            return IKB_ERR_FORMAT;
        }
        if (src_fmt == target_fmt) {
            err = io->read_at(io->ctx, blob_offset, dst_bytes, (size_t)raw_size);
            if (err != IKB_OK) {
                return err;
            }
            for (uint16_t y = 0u; y < enc_h; y++) {
                if (!ikb_pixel_row_padding_valid(src_fmt, dst_bytes + (size_t)y * (size_t)src_stride, enc_w, src_stride)) {
                    return IKB_ERR_FORMAT;
                }
            }
            return IKB_OK;
        }

        if (!need_fs && (scratch_alloc == NULL || scratch_alloc->alloc == NULL)) {
            return decode_raw_tiled_noheap(io, blob_offset, enc_w, enc_h, src_stride,
                                           src_fmt, target_fmt, dst_stride, eff_dither, dst_bytes);
        }
    }

    /* Fast path 2: PACKBITS codec with same format or zero-heap row streaming */
    if (codec == IKB_CODEC_PACKBITS) {
        if (src_fmt == target_fmt) {
            return decode_packbits_same_fmt(io, blob_offset, data_size, enc_w, enc_h, src_stride,
                                            src_fmt, dst_stride, dst_bytes);
        }
        if (!need_fs && src_stride <= 96u && (scratch_alloc == NULL || scratch_alloc->alloc == NULL)) {
            return decode_packbits_conv_noheap(io, blob_offset, data_size, enc_w, enc_h, src_stride,
                                               src_fmt, target_fmt, dst_stride, eff_dither, dst_bytes);
        }
    }

    /* General path using scratch_alloc (or 128 B stack buffer when data_size <= 128 and target == src) */
    if (codec == IKB_CODEC_LZ4_RAW) {
        if (raw_size < 13u || data_size == 0u || data_size >= raw_size) {
            return IKB_ERR_FORMAT;
        }
        if (src_fmt == target_fmt && data_size <= 128u) {
            uint8_t comp_tiny[128];
            err = io->read_at(io->ctx, blob_offset, comp_tiny, (size_t)data_size);
            if (err != IKB_OK) {
                return err;
            }
            err = ikb_lz4_decode(comp_tiny, (size_t)data_size, dst_bytes, (size_t)raw_size);
            if (err != IKB_OK) {
                return err;
            }
            for (uint16_t y = 0u; y < enc_h; y++) {
                if (!ikb_pixel_row_padding_valid(src_fmt, dst_bytes + (size_t)y * (size_t)src_stride, enc_w, src_stride)) {
                    return IKB_ERR_FORMAT;
                }
            }
            return IKB_OK;
        }
    }

    if (scratch_alloc == NULL || scratch_alloc->alloc == NULL || scratch_alloc->free == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    if (codec == IKB_CODEC_RAW) {
        uint8_t *raw_buf = (uint8_t *)scratch_alloc->alloc(scratch_alloc->ctx, (size_t)raw_size);
        if (raw_buf == NULL) {
            return IKB_ERR_NOMEM;
        }
        err = io->read_at(io->ctx, blob_offset, raw_buf, (size_t)raw_size);
        if (err == IKB_OK) {
            for (uint16_t y = 0u; y < enc_h; y++) {
                if (!ikb_pixel_row_padding_valid(src_fmt, raw_buf + (size_t)y * (size_t)src_stride, enc_w, src_stride)) {
                    err = IKB_ERR_FORMAT;
                    break;
                }
            }
        }
        if (err == IKB_OK) {
            err = ikb_pixel_convert(raw_buf, src_stride, src_fmt, dst_bytes, dst_stride, target_fmt, enc_w, enc_h, dither, scratch_alloc);
        }
        scratch_alloc->free(scratch_alloc->ctx, raw_buf);
        return err;
    }

    if (codec == IKB_CODEC_PACKBITS) {
        uint8_t *comp_buf = (uint8_t *)scratch_alloc->alloc(scratch_alloc->ctx, (size_t)data_size);
        if (comp_buf == NULL) {
            return IKB_ERR_NOMEM;
        }
        err = io->read_at(io->ctx, blob_offset, comp_buf, (size_t)data_size);
        if (err != IKB_OK) {
            scratch_alloc->free(scratch_alloc->ctx, comp_buf);
            return err;
        }
        uint8_t *raw_buf = (uint8_t *)scratch_alloc->alloc(scratch_alloc->ctx, (size_t)raw_size);
        if (raw_buf == NULL) {
            scratch_alloc->free(scratch_alloc->ctx, comp_buf);
            return IKB_ERR_NOMEM;
        }
        err = ikb_packbits_decode(comp_buf, (size_t)data_size, raw_buf, (uint32_t)src_stride, (uint32_t)enc_h);
        scratch_alloc->free(scratch_alloc->ctx, comp_buf);
        if (err == IKB_OK) {
            for (uint16_t y = 0u; y < enc_h; y++) {
                if (!ikb_pixel_row_padding_valid(src_fmt, raw_buf + (size_t)y * (size_t)src_stride, enc_w, src_stride)) {
                    err = IKB_ERR_FORMAT;
                    break;
                }
            }
        }
        if (err == IKB_OK) {
            err = ikb_pixel_convert(raw_buf, src_stride, src_fmt, dst_bytes, dst_stride, target_fmt, enc_w, enc_h, dither, scratch_alloc);
        }
        scratch_alloc->free(scratch_alloc->ctx, raw_buf);
        return err;
    }

    if (codec == IKB_CODEC_LZ4_RAW) {
        uint8_t *comp_buf = (uint8_t *)scratch_alloc->alloc(scratch_alloc->ctx, (size_t)data_size);
        if (comp_buf == NULL) {
            return IKB_ERR_NOMEM;
        }
        err = io->read_at(io->ctx, blob_offset, comp_buf, (size_t)data_size);
        if (err != IKB_OK) {
            scratch_alloc->free(scratch_alloc->ctx, comp_buf);
            return err;
        }
        if (src_fmt == target_fmt) {
            err = ikb_lz4_decode(comp_buf, (size_t)data_size, dst_bytes, (size_t)raw_size);
            scratch_alloc->free(scratch_alloc->ctx, comp_buf);
            if (err != IKB_OK) {
                return err;
            }
            for (uint16_t y = 0u; y < enc_h; y++) {
                if (!ikb_pixel_row_padding_valid(src_fmt, dst_bytes + (size_t)y * (size_t)src_stride, enc_w, src_stride)) {
                    return IKB_ERR_FORMAT;
                }
            }
            return IKB_OK;
        }

        uint8_t *raw_buf = (uint8_t *)scratch_alloc->alloc(scratch_alloc->ctx, (size_t)raw_size);
        if (raw_buf == NULL) {
            scratch_alloc->free(scratch_alloc->ctx, comp_buf);
            return IKB_ERR_NOMEM;
        }
        err = ikb_lz4_decode(comp_buf, (size_t)data_size, raw_buf, (size_t)raw_size);
        scratch_alloc->free(scratch_alloc->ctx, comp_buf);
        if (err == IKB_OK) {
            for (uint16_t y = 0u; y < enc_h; y++) {
                if (!ikb_pixel_row_padding_valid(src_fmt, raw_buf + (size_t)y * (size_t)src_stride, enc_w, src_stride)) {
                    err = IKB_ERR_FORMAT;
                    break;
                }
            }
        }
        if (err == IKB_OK) {
            err = ikb_pixel_convert(raw_buf, src_stride, src_fmt, dst_bytes, dst_stride, target_fmt, enc_w, enc_h, dither, scratch_alloc);
        }
        scratch_alloc->free(scratch_alloc->ctx, raw_buf);
        return err;
    }

    return IKB_ERR_FORMAT;
}
