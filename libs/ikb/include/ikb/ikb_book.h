#ifndef IKB_BOOK_H
#define IKB_BOOK_H

#include "ikb/ikb_chapter.h"
#include "ikb/ikb_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * IKB1 book container reader (design.md §5, §7.3)
 * ------------------------------------------------------------------------- */
typedef struct {
    ikb_io_t     io;
    ikb_limits_t limits;
    ikb_header_t hdr;
} ikb_reader_t;

ikb_err_t ikb_open(ikb_reader_t *r, const ikb_io_t *io, const ikb_limits_t *limits);

/* Return true from callback to continue, false to stop early (returns IKB_ERR_ABORTED).
 * Strings passed to callbacks are NOT NUL-terminated. */
typedef bool (*ikb_meta_cb)(uint16_t tag, const uint8_t *val, uint16_t slice_len,
                            uint16_t total_len, bool truncated, void *ctx);
typedef bool (*ikb_toc_cb)(uint32_t toc_index, const ikb_toc_entry_t *entry,
                           const char *title, uint16_t slice_len, bool truncated, void *ctx);

ikb_err_t ikb_read_meta(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc,
                        ikb_meta_cb cb, void *ctx);
ikb_err_t ikb_read_toc(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc,
                       ikb_toc_cb cb, void *ctx);

ikb_err_t ikb_read_cover(const ikb_reader_t *r, ikb_cover_hdr_t *out_hdr,
                         void *out_blob, size_t out_cap);
ikb_err_t ikb_decode_cover(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc,
                           ikb_pixel_fmt_t target_fmt, ikb_dither_t dither,
                           ikb_cover_hdr_t *out_hdr, void *out_pixels, size_t out_cap);

/* Visit each entry during the same batched pass as ikb_verify_index().
 * Entries are borrowed for the callback only. Discard all provisional
 * results unless the full scan (including CRC and flags) returns IKB_OK. */
typedef void (*ikb_index_cb)(uint32_t index, const ikb_chapter_entry_t *entry, void *ctx);
ikb_err_t ikb_scan_index(const ikb_reader_t *r, ikb_index_cb visit, void *ctx);
ikb_err_t ikb_verify_index(const ikb_reader_t *r);
ikb_err_t ikb_verify_index_uids(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc);

ikb_err_t ikb_get_chapter_entry(const ikb_reader_t *r, uint32_t index, ikb_chapter_entry_t *out);
ikb_err_t ikb_find_chapter_by_uid(const ikb_reader_t *r, uint32_t uid,
                                  uint32_t *out_index, ikb_chapter_entry_t *out);
ikb_err_t ikb_open_chapter(const ikb_reader_t *r, uint32_t index, ikc_reader_t *out_ch);

/* -------------------------------------------------------------------------
 * Metadata TLV encoding helpers (design.md §5.3)
 * ------------------------------------------------------------------------- */
ikb_err_t ikb_meta_append_raw(uint8_t *buf, size_t cap, size_t *inout_len,
                              uint16_t tag, const void *val, uint16_t val_len);
ikb_err_t ikb_meta_append_str(uint8_t *buf, size_t cap, size_t *inout_len,
                              uint16_t tag, const char *str, size_t str_len);
ikb_err_t ikb_meta_append_u64(uint8_t *buf, size_t cap, size_t *inout_len,
                              uint16_t tag, uint64_t val);

/* -------------------------------------------------------------------------
 * Streaming zero-transcode .ikc -> .ikb merger (design.md §5.7, §7.3)
 * Uses a constant 4 KiB heap copy buffer + N * 32 B wire index buffer.
 * ------------------------------------------------------------------------- */
typedef struct {
    const uint8_t *data;
    uint32_t       size;
    uint16_t       book_flags; /* optional hint flags: PAGE_IMAGES | VERTICAL_RTL */
} ikb_book_meta_buf_t;

typedef struct {
    uint16_t       orig_w;
    uint16_t       orig_h;
    uint16_t       enc_w;
    uint16_t       enc_h;
    uint16_t       stride;
    uint8_t        pixel_fmt;
    uint8_t        codec;
    uint16_t       flags;
    const uint8_t *data;
    uint32_t       data_size;
} ikb_cover_input_t;

typedef struct {
    uint32_t    chapter_index;
    uint32_t    text_offset;
    const char *title;
    uint16_t    title_len;
    uint8_t     level;
    uint8_t     flags;
} ikb_toc_input_t;

typedef struct {
    ikb_io_t    dst;
    ikb_alloc_t alloc;
    uint8_t    *copy_buf;          /* 4096 B heap buffer */
    uint8_t    *index_wire;        /* expected_chapters * 32 B */
    uint32_t    expected_chapters;
    uint32_t    added_chapters;
    uint32_t    toc_count;
    uint16_t    book_flags;
    bool        has_missing;
    bool        active;
    uint64_t    meta_offset;
    uint32_t    meta_size;
    uint32_t    meta_crc32;
    uint64_t    cover_offset;
    uint32_t    cover_size;
    uint32_t    cover_crc32;
    uint64_t    toc_offset;
    uint32_t    toc_size;
    uint32_t    toc_crc32;
    uint64_t    index_offset;
    uint32_t    index_size;
    uint64_t    write_offset;
} ikb_merger_t;

ikb_err_t ikb_merge_begin(ikb_merger_t *m, const ikb_io_t *dst,
                          const ikb_book_meta_buf_t *meta,
                          const ikb_cover_input_t *cover,
                          const ikb_toc_input_t *toc, uint32_t toc_count,
                          uint32_t expected_chapters, const ikb_alloc_t *alloc);
ikb_err_t ikb_merge_add_ikc(ikb_merger_t *m, const ikb_io_t *ikc_src, bool verify_images);
ikb_err_t ikb_merge_add_missing(ikb_merger_t *m, uint32_t chapter_uid,
                                uint32_t expected_text_raw_size);
ikb_err_t ikb_merge_finish(ikb_merger_t *m);
void      ikb_merge_abort(ikb_merger_t *m);

#ifdef __cplusplus
}
#endif

#endif /* IKB_BOOK_H */
