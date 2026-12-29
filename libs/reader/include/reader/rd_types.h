#ifndef RD_TYPES_H
#define RD_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ikb/ikb_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Text style bitmask (design.md §8.2, §8.4)
 * ------------------------------------------------------------------------- */
typedef enum {
    RD_STYLE_NORMAL    = 0,
    RD_STYLE_BOLD      = 1u << 0,
    RD_STYLE_ITALIC    = 1u << 1,
    RD_STYLE_CODE      = 1u << 2,
    RD_STYLE_HEADING   = 1u << 3,
    RD_STYLE_SUP       = 1u << 4,
    RD_STYLE_SUB       = 1u << 5,
    RD_STYLE_UNDERLINE = 1u << 6,
    RD_STYLE_STRIKE    = 1u << 7
} rd_style_flags_t;

/* -------------------------------------------------------------------------
 * Image display modes and footnote marker styles (design.md §8.3(1))
 * ------------------------------------------------------------------------- */
typedef enum {
    RD_IMAGE_ALL         = 0,
    RD_IMAGE_INLINE_ONLY = 1,
    RD_IMAGE_ALT_ONLY    = 2,
    RD_IMAGE_HIDDEN      = 3
} rd_image_mode_t;

typedef enum {
    RD_FOOTNOTE_CIRCLED = 0, /* ①..⑳, then (21), (22), ... */
    RD_FOOTNOTE_BRACKET = 1, /* [注1], [注2], ... */
    RD_FOOTNOTE_HIDDEN  = 2
} rd_footnote_style_t;

/* -------------------------------------------------------------------------
 * Horizontal mixed layout configuration (design.md §8.3(1))
 * Spacing fields < 0 (e.g. -1) derive automatically from normal face;
 * 0 means explicit zero gap.
 * ------------------------------------------------------------------------- */
typedef struct {
    uint16_t viewport_w;
    uint16_t viewport_h;
    uint16_t margin_left;
    uint16_t margin_right;
    uint16_t margin_top;
    uint16_t margin_bottom;
    uint16_t base_size_px;
    int16_t  line_gap;             /* < 0: auto line_height * 35 / 100 */
    int16_t  para_gap;             /* < 0: auto line_height * 60 / 100 */
    uint8_t  indent_em;            /* fullwidth em indent count (0 = none) */
    int16_t  letter_gap;           /* extra inter-character px (0 = none) */
    int16_t  cjk_latin_gap;        /* < 0: auto em_width / 5; 0 = disabled */
    bool     justify;              /* justify auto-wrapped body lines */
    bool     hang_punct;           /* allow up to 35% em hanging punctuation */
    bool     avoid_lone_last_char; /* pull 1 char for lone last CJK char */
    uint8_t  image_mode;           /* rd_image_mode_t (0..3) */
    uint16_t max_image_h;          /* 0: auto content_h * 65 / 100 */
    uint8_t  footnote_style;       /* rd_footnote_style_t (0..2) */
    bool     h1_align_left;        /* false (default): center h1; true: left */
} rd_layout_cfg_t;

void rd_layout_cfg_default(rd_layout_cfg_t *out_cfg);

/* -------------------------------------------------------------------------
 * Positioned glyph coordinate for draw callbacks (design.md §8.4(1))
 * ------------------------------------------------------------------------- */
typedef struct {
    uint32_t codepoint;
    int16_t  x;
} rd_glyph_pos_t;

/* -------------------------------------------------------------------------
 * Layout-independent reading anchor / persistence position (design.md §8.5)
 * ------------------------------------------------------------------------- */
typedef struct {
    uint32_t chapter_uid;
    uint32_t text_offset;
} rd_position_t;

/* -------------------------------------------------------------------------
 * E-Ink waveform refresh hint and stage timings (design.md §8.5, §9.1)
 * ------------------------------------------------------------------------- */
typedef enum {
    RD_REFRESH_FAST = 0,
    RD_REFRESH_GC16 = 1
} rd_refresh_hint_t;

typedef uint64_t (*rd_clock_us_fn)(void *ctx);

typedef struct {
    uint32_t open_us;
    uint32_t read_us;
    uint32_t layout_us;
    uint32_t image_us;
    uint32_t raster_us;
} rd_timings_t;

typedef struct {
    uint32_t          chapter_index;
    uint32_t          chapter_uid;
    uint32_t          page_index;
    uint32_t          page_count;
    uint32_t          text_offset;
    uint32_t          text_end_offset;
    uint32_t          progress_permille; /* 0..1000 */
    uint64_t          book_done_bytes;
    uint64_t          book_total_bytes;
    bool              missing_chapter;
    bool              has_images;
    uint16_t          footnote_count;
    rd_refresh_hint_t refresh_hint;
    rd_timings_t      timings;
} rd_page_info_t;

#ifdef __cplusplus
}
#endif

#endif /* RD_TYPES_H */
