#ifndef IKB_CHAPTER_H
#define IKB_CHAPTER_H

#include "ikb/ikb_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * IKC1 chapter reader and zero-copy view (design.md §4, §7.2)
 * Handle is < 160 B and safe to place on the stack.
 * ------------------------------------------------------------------------- */
typedef struct {
    ikb_io_t     io;
    uint64_t     base_offset;
    uint32_t     slice_size;
    ikb_limits_t limits;
    ikc_header_t hdr;
} ikc_reader_t;

typedef struct {
    uint32_t       chapter_uid;
    uint16_t       flags;
    uint32_t       char_count_utf16;
    const char    *text;           /* decompressed UTF-8 (NOT NUL-terminated) */
    uint32_t       text_size;      /* text_raw_size */
    const uint8_t *spans_raw;      /* span_count * 12 B LE wire table */
    uint32_t       span_count;
    const uint8_t *footnotes_raw;  /* footnote_count * 12 B LE wire table */
    uint16_t       footnote_count;
    const uint8_t *images_raw;     /* image_count * 40 B LE wire table */
    uint16_t       image_count;
    const char    *str_pool;       /* str_pool_size B (NOT NUL-terminated) */
    uint32_t       str_pool_size;
} ikc_chapter_view_t;

ikb_err_t ikc_open_slice(ikc_reader_t *r, const ikb_io_t *io,
                         uint64_t base_offset, uint32_t slice_size,
                         const ikb_limits_t *limits);
ikb_err_t ikc_open(ikc_reader_t *r, const ikb_io_t *io, const ikb_limits_t *limits);

ikb_err_t ikc_load_meta_and_text(const ikc_reader_t *r, const ikb_alloc_t *alloc,
                                 const ikb_alloc_t *scratch_alloc,
                                 void **out_owner_buf, ikc_chapter_view_t *out_view);

ikb_err_t ikc_view_span(const ikc_chapter_view_t *v, uint32_t i, ikb_span_t *out);
ikb_err_t ikc_view_footnote(const ikc_chapter_view_t *v, uint32_t i,
                            ikb_footnote_t *out, const char **out_text);
ikb_err_t ikc_view_image(const ikc_chapter_view_t *v, uint32_t i,
                         ikb_image_info_t *out, const char **out_alt);

ikb_err_t ikc_read_image_blob(const ikc_reader_t *r, const ikb_image_info_t *img,
                              void *out_blob, size_t out_cap);

ikb_err_t ikc_decode_image(const ikc_reader_t *r, const ikb_image_info_t *img,
                           const ikb_alloc_t *scratch_alloc,
                           ikb_pixel_fmt_t target_fmt, ikb_dither_t dither,
                           void *out_pixels, size_t out_cap);

/* -------------------------------------------------------------------------
 * TEXT_VERBATIM external UTF-16 offset conversion & sanitization helpers
 * (design.md §4.5 rules 7–8)
 * ------------------------------------------------------------------------- */
ikb_err_t ikc_utf8_to_ext_utf16(const ikc_chapter_view_t *v,
                                uint32_t utf8_offset,
                                uint32_t *out_ext_utf16);
ikb_err_t ikc_ext_utf16_to_utf8(const ikc_chapter_view_t *v,
                                uint32_t ext_utf16_offset,
                                uint32_t *out_utf8_offset);

/* Equal-UTF16-length control-character sanitizer for TEXT_VERBATIM writers:
 *   - '\r' before '\n' -> U+200B; standalone '\r' -> '\n'
 *   - '\t' when allow_tab == false -> ' ' (0x20)
 *   - other disallowed C0 (except '\n'), DEL (0x7F), and C1 (U+0080..U+009F) -> U+200B
 * If dst == NULL, computes required UTF-8 byte length in *out_len. */
ikb_err_t ikc_sanitize_verbatim_utf8(const char *src, size_t src_len,
                                     bool allow_tab,
                                     char *dst, size_t dst_cap,
                                     size_t *out_len);

/* -------------------------------------------------------------------------
 * IKC1 chapter writer (design.md §4.1, §7.2)
 * Supports write-only dst (dst->read_at == NULL) via ikb_crc32_combine().
 * ------------------------------------------------------------------------- */
typedef struct {
    uint32_t    text_offset;
    const char *text;
    uint16_t    text_len;
    uint16_t    flags;
} ikc_footnote_input_t;

typedef struct {
    uint32_t    text_offset;
    uint16_t    orig_w;
    uint16_t    orig_h;
    uint16_t    enc_w;
    uint16_t    enc_h;
    uint16_t    stride;
    uint8_t     pixel_fmt;
    uint8_t     codec;
    uint16_t    flags;
    const char *alt;
    uint16_t    alt_len;
    uint32_t    raw_size;
} ikc_image_input_t;

typedef struct {
    uint32_t                    chapter_uid;
    uint16_t                    flags;            /* optional mode flags: PAGE_IMAGES | TEXT_VERBATIM */
    uint8_t                     text_codec;       /* IKB_CODEC_RAW or IKB_CODEC_LZ4_RAW */
    bool                        compute_utf16;    /* auto-fill char_count_utf16 */
    uint32_t                    char_count_utf16; /* if non-zero, verified against actual UTF-16 count */
    const char                 *text;
    uint32_t                    text_size;
    const ikb_span_t           *spans;
    uint32_t                    span_count;
    const ikc_footnote_input_t *footnotes;
    uint16_t                    footnote_count;
    const ikc_image_input_t    *images;
    uint16_t                    image_count;
} ikc_build_meta_t;

typedef ikb_err_t (*ikc_image_blob_cb)(uint16_t image_index,
                                       ikb_sink_fn write_fn, void *sink, void *ctx);

ikb_err_t ikc_write(const ikb_io_t *dst, const ikc_build_meta_t *meta,
                    ikc_image_blob_cb emit_image, void *emit_ctx,
                    const ikb_alloc_t *scratch_alloc, ikc_header_t *out_hdr);

#ifdef __cplusplus
}
#endif

#endif /* IKB_CHAPTER_H */
