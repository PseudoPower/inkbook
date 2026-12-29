#ifndef RD_FONT_H
#define RD_FONT_H

#include "reader/rd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Two-tier font abstraction (design.md §8.2)
 *   - rd_face_t: concrete pixel size & weight with metrics, advance, and
 *     glyph rasterization.
 *   - rd_font_t: resolves an rd_text_style_t to the closest rd_face_t.
 *
 * Lifetime contract: rd_glyph_t.bitmap remains valid until the next
 * get_glyph() call on ANY face belonging to the same rd_font_t.
 * Layout (rd_layout_build) ONLY calls measure_advance (and optional prewarm).
 * ------------------------------------------------------------------------- */
typedef struct {
    uint8_t  flags;         /* rd_style_flags_t bitmask */
    uint8_t  heading_level; /* 0 = non-heading, 1..6 */
    uint16_t size_px;       /* requested size (base_size_px * style ratio) */
} rd_text_style_t;

typedef struct {
    const uint8_t *bitmap;  /* A8 (0=transparent, 255=black) or I1 (MSB-first 1=ink) */
    uint16_t       width;
    uint16_t       height;
    uint16_t       stride;
    int16_t        bearing_x;
    int16_t        bearing_y; /* upward offset from baseline */
    int16_t        advance;
    uint8_t        is_a8;     /* 1 = 8-bit alpha, 0 = 1-bit bitmap */
} rd_glyph_t;

typedef struct {
    uint16_t size_px;
    int16_t  line_height;
    int16_t  ascent;
    int16_t  em_width;
    uint8_t  real_styles; /* native style bits (e.g. RD_STYLE_BOLD); missing synthesized */
    int16_t (*measure_advance)(void *ctx, uint32_t codepoint);
    bool    (*get_glyph)(void *ctx, uint32_t codepoint, rd_glyph_t *out);
    bool    (*prewarm)(void *ctx, const char *utf8, size_t len);
    void   *ctx;
} rd_face_t;

typedef struct {
    const rd_face_t *(*resolve)(void *ctx, const rd_text_style_t *style);
    void            *ctx;
} rd_font_t;

/* Compute exact integer target size_px from base_size_px using §8.2 ratios:
 *   h1 = 150/100, h2 = 130/100, h3 = 115/100, h4..6 = 100/100, SUP/SUB = 70/100. */
uint16_t rd_style_target_size(uint16_t base_size_px, uint8_t style_flags, uint8_t heading_level);

#ifdef __cplusplus
}
#endif

#endif /* RD_FONT_H */
