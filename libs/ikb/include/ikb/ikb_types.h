#ifndef IKB_TYPES_H
#define IKB_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Error codes (design.md §7.1)
 * ------------------------------------------------------------------------- */
typedef enum {
    IKB_OK              =  0,
    IKB_ERR_INVALID_ARG = -1,
    IKB_ERR_IO          = -2,
    IKB_ERR_NOMEM       = -3,
    IKB_ERR_FORMAT      = -4,   /* includes truncation (EOF) or invariant mismatch */
    IKB_ERR_CRC         = -5,
    IKB_ERR_UNSUPPORTED = -6,   /* unsupported version / incompat flag / JPEG|PNG without host decoder */
    IKB_ERR_NOT_FOUND   = -7,   /* includes missing chapter placeholder */
    IKB_ERR_ABORTED     = -8,
    IKB_ERR_LIMIT       = -9
} ikb_err_t;

const char *ikb_err_str(ikb_err_t err);

/* -------------------------------------------------------------------------
 * Binary format constants, flags, and enums (design.md §3–§5)
 * ------------------------------------------------------------------------- */
#define IKC_VERSION               1u
#define IKC_HEADER_SIZE           64u
#define IKC_HEADER_CRC_COVER_SIZE 56u
#define IKC_SPAN_ENTRY_SIZE       12u
#define IKC_FOOTNOTE_ENTRY_SIZE   12u
#define IKC_IMAGE_ENTRY_SIZE      40u

#define IKB_VERSION               1u
#define IKB_HEADER_SIZE           96u
#define IKB_HEADER_CRC_COVER_SIZE 92u
#define IKB_COVER_HEADER_SIZE     16u
#define IKB_TOC_ENTRY_SIZE        16u
#define IKB_INDEX_ENTRY_SIZE      32u

/* IKC1 Header flags (design.md §4.2) */
#define IKC_FLAG_HAS_IMAGES         (1u << 0)
#define IKC_FLAG_HAS_FOOTNOTES      (1u << 1)
#define IKC_FLAG_HAS_SPANS          (1u << 2)
#define IKC_FLAG_PAGE_IMAGES        (1u << 3)
#define IKC_FLAG_TEXT_VERBATIM      (1u << 4)
#define IKC_FLAG_HAS_MISSING_IMAGES (1u << 5)
#define IKC_FLAG_COMPAT_MASK        0x00FFu
#define IKC_FLAG_KNOWN_COMPAT_MASK  0x003Fu
#define IKC_FLAG_INCOMPAT_MASK      0xFF00u

/* IKB1 Header flags (design.md §5.2) */
#define IKB_FLAG_HAS_COVER            (1u << 0)
#define IKB_FLAG_HAS_TOC              (1u << 1)
#define IKB_FLAG_PAGE_IMAGES          (1u << 2)
#define IKB_FLAG_VERTICAL_RTL         (1u << 3)
#define IKB_FLAG_HAS_MISSING_CHAPTERS (1u << 4)
#define IKB_FLAG_COMPAT_MASK          0x00FFu
#define IKB_FLAG_KNOWN_COMPAT_MASK    0x001Fu
#define IKB_FLAG_INCOMPAT_MASK        0xFF00u

/* Compression codecs (design.md §3.2–§3.3, §4.2) */
typedef enum {
    IKB_CODEC_RAW      = 0,
    IKB_CODEC_PACKBITS = 1,
    IKB_CODEC_LZ4_RAW  = 2
} ikb_codec_t;

/* Pixel formats (design.md §3.4) */
typedef enum {
    IKB_PIX_NONE = 0,
    IKB_PIX_I1   = 1,
    IKB_PIX_I2   = 2,
    IKB_PIX_I4   = 3,
    IKB_PIX_L8   = 4,
    IKB_PIX_JPEG = 16,
    IKB_PIX_PNG  = 17
} ikb_pixel_fmt_t;

/* Dithering modes (design.md §7.1) */
typedef enum {
    IKB_DITHER_NONE   = 0,
    IKB_DITHER_BAYER4 = 1,
    IKB_DITHER_FS     = 2
} ikb_dither_t;

/* Span kinds (design.md §4.3(1)) */
typedef enum {
    /* Block-level kinds (1..15) */
    IKB_SPAN_HEADING       = 1,
    IKB_SPAN_QUOTE         = 2,
    IKB_SPAN_CODE_BLOCK    = 3,
    IKB_SPAN_ALIGN         = 4,
    IKB_SPAN_HR            = 5,
    IKB_SPAN_LIST_ITEM     = 6,   /* reserved v2; v1 writers MUST NOT emit */
    IKB_SPAN_TABLE         = 7,   /* reserved v2; v1 writers MUST NOT emit */

    /* Inline kinds (16..127) */
    IKB_SPAN_BOLD          = 16,
    IKB_SPAN_ITALIC        = 17,
    IKB_SPAN_UNDERLINE     = 18,
    IKB_SPAN_STRIKE        = 19,
    IKB_SPAN_INLINE_CODE   = 20,
    IKB_SPAN_SUP           = 21,
    IKB_SPAN_SUB           = 22,
    IKB_SPAN_LINK          = 23,  /* reserved v2; v1 writers MUST NOT emit */
    IKB_SPAN_EMPHASIS_DOTS = 24,  /* reserved v2; v1 writers MUST NOT emit */
    IKB_SPAN_RUBY          = 25   /* reserved v2; v1 writers MUST NOT emit */
} ikb_span_kind_t;

/* Alignment values for IKB_SPAN_ALIGN.arg */
typedef enum {
    IKB_ALIGN_DEFAULT = 0,
    IKB_ALIGN_LEFT    = 1,
    IKB_ALIGN_CENTER  = 2,
    IKB_ALIGN_RIGHT   = 3
} ikb_align_t;

/* Images[].flags and Cover.flags (design.md §4.3(3), §5.4) */
#define IKB_IMG_FLAG_IS_INLINE         (1u << 0)
#define IKB_IMG_FLAG_DITHERED          (1u << 1)
#define IKB_IMG_FLAG_FULL_PAGE         (1u << 2)
#define IKB_IMG_FLAG_TRANSPARENT_WHITE (1u << 3)
#define IKB_IMG_FLAG_SOURCE_MISSING    (1u << 4)
#define IKB_IMG_FLAG_KNOWN_MASK        0x001Fu

/* Metadata TLV tags (design.md §5.3) */
typedef enum {
    IKB_META_TITLE       = 0x0001,
    IKB_META_AUTHOR      = 0x0002,
    IKB_META_LANG        = 0x0003,
    IKB_META_BOOK_ID     = 0x0004,
    IKB_META_PUBLISHER   = 0x0005,
    IKB_META_ISBN        = 0x0006,
    IKB_META_SERIES      = 0x0007,
    IKB_META_DESCRIPTION = 0x0008,
    IKB_META_SOURCE_VER  = 0x0009,
    IKB_META_CREATED_AT  = 0x000A,
    IKB_META_GENERATOR   = 0x000B,
    IKB_META_PRIVATE_MIN = 0x8000
} ikb_meta_tag_t;

/* -------------------------------------------------------------------------
 * Stateless random-access IO, allocator, limits, and sink (design.md §7.1)
 * ------------------------------------------------------------------------- */
typedef struct {
    ikb_err_t (*read_at)(void *ctx, uint64_t offset, void *buf, size_t n);
    ikb_err_t (*write_at)(void *ctx, uint64_t offset, const void *buf, size_t n);
    ikb_err_t (*get_size)(void *ctx, uint64_t *out_size);
    ikb_err_t (*sync)(void *ctx);
    void     *ctx;
} ikb_io_t;

typedef struct {
    void *(*alloc)(void *ctx, size_t size);
    void  (*free)(void *ctx, void *ptr);
    void *ctx;
} ikb_alloc_t;

#define IKB_DEFAULT_MAX_TEXT_BYTES      (16u * 1024u * 1024u)
#define IKB_DEFAULT_MAX_SPANS           1048576u
#define IKB_DEFAULT_MAX_IMAGE_RAW_BYTES (4u * 1024u * 1024u)
#define IKB_DEFAULT_MAX_META_BYTES      (256u * 1024u)
#define IKB_DEFAULT_MAX_TOC_BYTES       (2u * 1024u * 1024u)
#define IKB_DEFAULT_MAX_CHAPTERS        65535u

typedef struct {
    uint32_t max_text_bytes;
    uint32_t max_spans;
    uint32_t max_image_raw_bytes;
    uint32_t max_meta_bytes;
    uint32_t max_toc_bytes;
    uint32_t max_chapters;
} ikb_limits_t;

void ikb_limits_default(ikb_limits_t *out);

typedef ikb_err_t (*ikb_sink_fn)(void *sink, const void *buf, size_t n);

/* -------------------------------------------------------------------------
 * Decoded wire-table and header structures (design.md §4–§5)
 * ------------------------------------------------------------------------- */
typedef struct {
    uint32_t text_offset;
    uint32_t length;
    uint8_t  kind;
    uint8_t  arg;
    uint16_t flags;
} ikb_span_t;

typedef struct {
    uint32_t text_offset;
    uint32_t str_offset;
    uint16_t str_len;
    uint16_t flags;
} ikb_footnote_t;

typedef struct {
    uint32_t text_offset;
    uint16_t orig_w;
    uint16_t orig_h;
    uint16_t enc_w;
    uint16_t enc_h;
    uint16_t stride;
    uint8_t  pixel_fmt;
    uint8_t  codec;
    uint16_t flags;
    uint16_t alt_len;
    uint32_t alt_offset;
    uint32_t data_offset;
    uint32_t data_size;
    uint32_t raw_size;
    uint32_t data_crc32;
} ikb_image_info_t;

typedef struct {
    uint16_t version;
    uint16_t flags;
    uint32_t chapter_uid;
    uint32_t total_size;
    uint32_t meta_text_size;
    uint32_t text_offset;
    uint32_t text_raw_size;
    uint32_t text_disk_size;
    uint8_t  text_codec;
    uint8_t  reserved0;
    uint16_t footnote_count;
    uint16_t image_count;
    uint16_t reserved1;
    uint32_t span_count;
    uint32_t str_pool_offset;
    uint32_t str_pool_size;
    uint32_t char_count_utf16;
    uint32_t header_crc32;
    uint32_t meta_text_crc32;
} ikc_header_t;

typedef struct {
    uint16_t version;
    uint16_t flags;
    uint32_t chapter_count;
    uint32_t toc_count;
    uint64_t file_size;
    uint64_t meta_offset;
    uint32_t meta_size;
    uint32_t meta_crc32;
    uint64_t cover_offset;
    uint32_t cover_size;
    uint32_t cover_crc32;
    uint64_t toc_offset;
    uint32_t toc_size;
    uint32_t toc_crc32;
    uint64_t index_offset;
    uint32_t index_size;
    uint32_t index_crc32;
    uint32_t reserved;
    uint32_t header_crc32;
} ikb_header_t;

typedef struct {
    uint16_t orig_w;
    uint16_t orig_h;
    uint16_t enc_w;
    uint16_t enc_h;
    uint16_t stride;
    uint8_t  pixel_fmt;
    uint8_t  codec;
    uint16_t flags;
    uint16_t reserved;
    uint32_t data_size; /* cover_size - 16 */
} ikb_cover_hdr_t;

typedef struct {
    uint32_t chapter_index;
    uint32_t text_offset;
    uint32_t title_offset;
    uint16_t title_len;
    uint8_t  level;
    uint8_t  flags;
} ikb_toc_entry_t;

typedef struct {
    uint64_t offset;
    uint32_t size;
    uint32_t chapter_uid;
    uint32_t text_raw_size;
    uint32_t char_count_utf16;
    uint16_t image_count;
    uint16_t flags;
    uint32_t meta_text_crc32;
} ikb_chapter_entry_t;

static inline bool ikb_chapter_entry_is_missing(const ikb_chapter_entry_t *e) {
    return e != NULL && e->offset == 0u && e->size == 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* IKB_TYPES_H */
