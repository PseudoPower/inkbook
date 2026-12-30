#ifndef RD_INTERNAL_H
#define RD_INTERNAL_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ikb/ikb_book.h"
#include "ikb/ikb_chapter.h"
#include "ikb/ikb_codec.h"
#include "ikb/ikb_types.h"
#include "reader/rd_font.h"
#include "reader/rd_layout.h"
#include "reader/rd_render.h"
#include "reader/rd_session.h"
#include "reader/rd_source.h"
#include "reader/rd_types.h"

/* -------------------------------------------------------------------------
 * Overflow-safe size helpers
 * ------------------------------------------------------------------------- */
static inline bool rd_mul_size(size_t a, size_t b, size_t *out) {
    if (a != 0u && b > SIZE_MAX / a) {
        return false;
    }
    *out = a * b;
    return true;
}

static inline bool rd_add_size(size_t a, size_t b, size_t *out) {
    if (a > SIZE_MAX - b) {
        return false;
    }
    *out = a + b;
    return true;
}

/* -------------------------------------------------------------------------
 * UTF-8, default-ignorable, and footnote marker helpers (rd_utf8.c)
 * ------------------------------------------------------------------------- */
size_t   rd_utf8_decode_one(const uint8_t *s, size_t len, uint32_t *out_cp);
bool     rd_is_default_ignorable(uint32_t cp);
uint32_t rd_utf8_count_utf16(const uint8_t *s, size_t len);
uint8_t  rd_format_footnote_marker(uint16_t footnote_index, uint8_t footnote_style,
                                   uint32_t out_cps[10]);

/* -------------------------------------------------------------------------
 * Kinsoku and UAX #14 minimal classification helpers (rd_linebreak.c)
 * ------------------------------------------------------------------------- */
typedef enum {
    RD_UNIT_NONE  = 0,
    RD_UNIT_SPACE = 1,
    RD_UNIT_WORD  = 2,
    RD_UNIT_CJK   = 3,
    RD_UNIT_PUNCT = 4,
    RD_UNIT_IMAGE = 5,
    RD_UNIT_TAB   = 6
} rd_unit_kind_t;

bool rd_is_kinsoku_no_start_raw(uint32_t cp);
bool rd_is_kinsoku_no_end_raw(uint32_t cp);
bool rd_is_ascii_quote(uint32_t cp);
bool rd_ascii_quote_is_opening(uint32_t prev_cp, bool has_prev);
bool rd_is_kinsoku_no_start_ctx(uint32_t cp, uint32_t prev_cp, bool has_prev);
bool rd_is_kinsoku_no_end_ctx(uint32_t cp, uint32_t prev_cp, bool has_prev);
bool rd_is_indivisible_pair(uint32_t cp1, uint32_t cp2);
bool rd_is_cjk_char(uint32_t cp);
bool rd_is_fullwidth_punct(uint32_t cp);
bool rd_is_word_letter(uint32_t cp);
bool rd_is_ascii_digit(uint32_t cp);
bool rd_is_combining_mark(uint32_t cp);
/* Only internal apostrophes and numeric separators depend on the next
 * scalar. Avoid decoding every other character twice during each pass. */
static inline bool rd_word_needs_lookahead(uint32_t cp) {
    return cp == 0x0027u || cp == 0x2019u || cp == 0x002Eu || cp == 0x002Cu;
}

bool rd_is_word_char_ctx(uint32_t cp, uint32_t prev_cp, bool has_prev,
                         uint32_t next_cp, bool has_next);
bool rd_is_hyphen_break_ctx(uint32_t cp, uint32_t prev_cp, bool has_prev,
                            uint32_t next_cp, bool has_next);

/* -------------------------------------------------------------------------
 * Shared inline style, image sizing, and shaping helpers (rd_shape.c)
 * ------------------------------------------------------------------------- */
typedef struct {
    int16_t  total_w;
    int16_t  line_h;
    int16_t  ascent;
    uint16_t space_count;
    uint16_t cjk_gap_count;
} rd_line_metrics_t;

uint8_t rd_inline_style_at(const ikc_chapter_view_t *view,
                           uint32_t first_span_idx,
                           uint32_t byte_pos,
                           uint8_t base_flags);

uint32_t rd_lower_bound_span(const ikc_chapter_view_t *view, uint32_t min_offset);
uint16_t rd_lower_bound_footnote(const ikc_chapter_view_t *view, uint32_t min_offset);
uint16_t rd_lower_bound_image(const ikc_chapter_view_t *view, uint32_t min_offset);

const rd_face_t *rd_resolve_face(const rd_font_t *font, uint16_t base_size_px,
                                 uint8_t style_flags, uint8_t heading_level,
                                 const rd_face_t *fallback_face);

void rd_calc_inline_image_box(const rd_layout_cfg_t *cfg,
                              const rd_face_t *face,
                              const ikb_image_info_t *img,
                              uint16_t *out_w,
                              uint16_t *out_h,
                              bool *out_is_alt,
                              bool *out_hidden);

void rd_calc_block_image_box(const rd_layout_cfg_t *cfg,
                             uint16_t eff_max_image_h,
                             int16_t avail_w,
                             int16_t normal_em_width,
                             int16_t normal_line_height,
                             const ikb_image_info_t *img,
                             uint16_t *out_w,
                             uint16_t *out_h,
                             bool *out_is_alt,
                             bool *out_full_page,
                             bool *out_hidden);

/* Layout already knows the paragraph. Standalone rendering passes NULL. */
typedef struct {
    uint32_t start, end;
} rd_para_bounds_t;

ikb_err_t rd_shape_line_ex(const rd_layout_t *layout, const rd_item_t *item,
                           const rd_font_t *font, const rd_para_bounds_t *para,
                           const rd_shape_cb_t *cb,
                           void *ctx, rd_line_metrics_t *out_metrics);

/* Internal page renderer supporting binary (I1) vs grayscale code-box decoration */
ikb_err_t rd_render_page_ex(const rd_layout_t *layout, uint32_t page_index,
                            const rd_font_t *font, bool binary_decorations,
                            const rd_draw_ops_t *ops, void *ctx);

void rd_emit_alt_box(const rd_draw_ops_t *ops, void *ctx,
                     const rd_font_t *font, uint16_t base_size_px,
                     int16_t x, int16_t y, uint16_t w, uint16_t h,
                     const char *alt, uint16_t alt_len, bool is_inline);

/* Attach the verified book cache or build an index owned by this session. */
ikb_err_t rd_session_init_index(rd_session_t *s);

#endif /* RD_INTERNAL_H */
