#ifndef IKB_CODEC_H
#define IKB_CODEC_H

#include "ikb/ikb_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * IEEE 802.3 CRC-32 (16-entry nibble table) + GF(2) combine (design.md §3.1)
 * Initial seed for ikb_crc32_update is 0.
 * ------------------------------------------------------------------------- */
uint32_t ikb_crc32_update(uint32_t crc, const void *data, size_t len);
uint32_t ikb_crc32(const void *data, size_t len);
uint32_t ikb_crc32_combine(uint32_t crc1, uint32_t crc2, uint64_t len2);

/* -------------------------------------------------------------------------
 * PackBits RLE (per-row independent, zero runs crossing row boundaries)
 * (design.md §3.2)
 * ------------------------------------------------------------------------- */
size_t    ikb_packbits_compress_bound(uint32_t stride, uint32_t rows);
ikb_err_t ikb_packbits_encode_row(const uint8_t *src, size_t stride,
                                  uint8_t *dst, size_t dst_cap, size_t *out_len);
ikb_err_t ikb_packbits_encode(const uint8_t *src, uint32_t stride, uint32_t rows,
                              uint8_t *dst, size_t dst_cap, size_t *out_len);
ikb_err_t ikb_packbits_decode_row(const uint8_t *src, size_t src_len,
                                  size_t *inout_src_pos,
                                  uint8_t *dst_row, size_t stride);
ikb_err_t ikb_packbits_decode(const uint8_t *src, size_t src_len,
                              uint8_t *dst, uint32_t stride, uint32_t rows);

/* Zero-heap IO streaming PackBits row decoder (< 128 B struct) */
typedef struct {
    ikb_io_t io;
    uint64_t cur_offset;
    uint64_t end_offset;
    uint8_t  buf[64];
    uint8_t  buf_pos;
    uint8_t  buf_len;
} ikb_packbits_stream_t;

void      ikb_packbits_stream_init(ikb_packbits_stream_t *st, const ikb_io_t *io,
                                   uint64_t start_offset, uint32_t data_size);
ikb_err_t ikb_packbits_stream_decode_row(ikb_packbits_stream_t *st,
                                         uint8_t *dst_row, size_t stride);
ikb_err_t ikb_packbits_stream_finish(ikb_packbits_stream_t *st);

/* -------------------------------------------------------------------------
 * LZ4 Raw Block codec (design.md §3.3)
 *
 * Encoder strictly follows official LZ4 block-tail rules:
 *   - last 5 bytes are literals;
 *   - last match starts >= 12 bytes before end of block;
 *   - if raw_size < 13 or compressed output >= raw_size (or > dst_cap),
 *     returns IKB_ERR_ABORTED so caller falls back to IKB_CODEC_RAW.
 * ------------------------------------------------------------------------- */
#define IKB_LZ4_HASH_LOG     12u
#define IKB_LZ4_HASH_ENTRIES (1u << IKB_LZ4_HASH_LOG)
#define IKB_LZ4_SCRATCH_SIZE (IKB_LZ4_HASH_ENTRIES * sizeof(uint32_t)) /* 16384 B */

ikb_err_t ikb_lz4_decode(const uint8_t *src, size_t src_len,
                         uint8_t *dst, size_t raw_size);
ikb_err_t ikb_lz4_encode_with_scratch(const uint8_t *src, size_t raw_size,
                                      uint8_t *dst, size_t dst_cap,
                                      void *scratch_16k, size_t *out_len);
ikb_err_t ikb_lz4_encode(const uint8_t *src, size_t raw_size,
                         uint8_t *dst, size_t dst_cap,
                         const ikb_alloc_t *scratch_alloc, size_t *out_len);

/* -------------------------------------------------------------------------
 * E-Ink grayscale pixel pack/unpack, dithering, and integer scaling
 * (design.md §3.4, §8.4)
 * ------------------------------------------------------------------------- */
uint32_t  ikb_pixel_bpp(ikb_pixel_fmt_t fmt);
bool      ikb_pixel_fmt_is_native(ikb_pixel_fmt_t fmt);
ikb_err_t ikb_pixel_calc_stride(ikb_pixel_fmt_t fmt, uint16_t width, uint16_t *out_stride);
bool      ikb_pixel_row_padding_valid(ikb_pixel_fmt_t fmt, const uint8_t *row,
                                      uint16_t width, uint16_t stride);

ikb_err_t ikb_pixel_unpack_row_l8(ikb_pixel_fmt_t src_fmt, const uint8_t *src_row,
                                  uint8_t *dst_l8, uint16_t width);
ikb_err_t ikb_pixel_pack_row_l8(const uint8_t *src_l8, uint8_t *dst_row,
                                uint16_t width, uint16_t y,
                                ikb_pixel_fmt_t dst_fmt, ikb_dither_t dither);

/* Convert between any native formats (I1/I2/I4/L8).
 * scratch_alloc is only required when dither == IKB_DITHER_FS and target bpp < src bpp. */
ikb_err_t ikb_pixel_convert(const uint8_t *src, uint16_t src_stride, ikb_pixel_fmt_t src_fmt,
                            uint8_t *dst, uint16_t dst_stride, ikb_pixel_fmt_t dst_fmt,
                            uint16_t width, uint16_t height,
                            ikb_dither_t dither, const ikb_alloc_t *scratch_alloc);

/* Pure integer L8 image scaling helpers (zero floating point, zero heap) */
ikb_err_t ikb_pixel_scale_bilinear_l8(const uint8_t *src, uint16_t src_w, uint16_t src_h, uint16_t src_stride,
                                      uint8_t *dst, uint16_t dst_w, uint16_t dst_h, uint16_t dst_stride);
ikb_err_t ikb_pixel_scale_box_l8(const uint8_t *src, uint16_t src_w, uint16_t src_h, uint16_t src_stride,
                                 uint8_t *dst, uint16_t dst_w, uint16_t dst_h, uint16_t dst_stride);

#ifdef __cplusplus
}
#endif

#endif /* IKB_CODEC_H */
