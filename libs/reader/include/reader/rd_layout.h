#ifndef RD_LAYOUT_H
#define RD_LAYOUT_H

#include "ikb/ikb_chapter.h"
#include "reader/rd_font.h"
#include "reader/rd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Compact layout item and page index (design.md §8.3(4))
 * Zero text copies; sizeof(rd_item_t) == 24 bytes.
 * ------------------------------------------------------------------------- */
typedef enum {
    RD_ITEM_TEXT_LINE   = 1,
    RD_ITEM_EMPTY_PARA  = 2,
    RD_ITEM_HR          = 3,
    RD_ITEM_BLOCK_IMAGE = 4
} rd_item_kind_t;

#define RD_ITEM_FLAG_JUSTIFY      (1u << 0)
#define RD_ITEM_FLAG_SOFT_HYPHEN  (1u << 1)
#define RD_ITEM_FLAG_CODE_BLOCK   (1u << 2)
#define RD_ITEM_FLAG_ALT_BOX      (1u << 3)
#define RD_ITEM_FLAG_FULL_PAGE    (1u << 4)
#define RD_ITEM_FLAG_INC_START_FN (1u << 5)
#define RD_ITEM_FLAG_INC_END_FN   (1u << 6)
#define RD_ITEM_FLAG_PARA_START   (1u << 7)

typedef struct {
    uint32_t text_offset;
    uint32_t text_len;
    int16_t  x;
    int16_t  y;
    int16_t  w;
    int16_t  h;
    uint16_t image_index;   /* valid when kind == RD_ITEM_BLOCK_IMAGE */
    int16_t  extra_px;      /* slack px distributed when RD_ITEM_FLAG_JUSTIFY */
    uint8_t  kind;          /* rd_item_kind_t */
    uint8_t  flags;         /* RD_ITEM_FLAG_* bitmask */
    uint8_t  quote_depth;   /* max(active QUOTE.arg) */
    uint8_t  heading_level; /* 0 = normal, 1..6 = heading */
} rd_item_t;

typedef struct {
    uint16_t    footnote_index; /* 0-based index into chapter Footnotes[] */
    uint32_t    text_offset;
    const char *text;           /* slice in view->str_pool (NOT NUL-terminated) */
    uint16_t    text_len;
} rd_page_footnote_t;

typedef struct {
    const ikc_chapter_view_t *view;
    rd_layout_cfg_t           cfg;
    ikb_alloc_t               alloc;
    int16_t                   eff_line_gap;
    int16_t                   eff_para_gap;
    int16_t                   eff_cjk_latin_gap;
    uint16_t                  eff_max_image_h;
    int16_t                   normal_em_width;
    int16_t                   normal_line_height;
    int16_t                   normal_ascent;
    rd_item_t                *items;
    uint32_t                  item_count;
    uint32_t                  item_cap;
    uint32_t                 *page_starts; /* length page_count + 1 */
    uint32_t                  page_count;
    uint32_t                  page_cap;
} rd_layout_t;

ikb_err_t rd_layout_build(rd_layout_t *out_layout,
                          const ikc_chapter_view_t *view,
                          const rd_font_t *font,
                          const rd_layout_cfg_t *cfg,
                          const ikb_alloc_t *alloc);
void      rd_layout_free(rd_layout_t *layout);

uint32_t  rd_layout_page_count(const rd_layout_t *layout);
uint32_t  rd_layout_page_offset(const rd_layout_t *layout, uint32_t page_index);
uint32_t  rd_layout_page_end_offset(const rd_layout_t *layout, uint32_t page_index);
bool      rd_layout_page_has_images(const rd_layout_t *layout, uint32_t page_index);

/* O(log P) binary search for the page containing utf8_offset */
uint32_t  rd_layout_page_at(const rd_layout_t *layout, uint32_t utf8_offset);

ikb_err_t rd_layout_page_items(const rd_layout_t *layout, uint32_t page_index,
                               const rd_item_t **out_items, uint32_t *out_count);

/* Zero-copy footnote query for page_index.
 * Returns total footnotes appearing on the page; writes up to max_notes into out_notes. */
uint16_t  rd_layout_page_footnotes(const rd_layout_t *layout, uint32_t page_index,
                                   rd_page_footnote_t *out_notes, uint16_t max_notes);

/* -------------------------------------------------------------------------
 * Single shared line shaper (design.md §8.3(4))
 * Used identically by layout verification, rd_render_page(), and rd_raster_page().
 * ------------------------------------------------------------------------- */
typedef struct {
    void (*on_glyph)(int16_t x, int16_t baseline_y, int16_t advance,
                     uint32_t codepoint, const rd_face_t *face,
                     uint8_t style_flags, void *ctx);
    void (*on_inline_image)(int16_t x, int16_t y, uint16_t draw_w, uint16_t draw_h,
                            uint16_t image_index, const ikb_image_info_t *info,
                            bool is_alt_placeholder, void *ctx);
} rd_shape_cb_t;

ikb_err_t rd_shape_line(const rd_layout_t *layout, const rd_item_t *item,
                        const rd_font_t *font, const rd_shape_cb_t *cb,
                        void *ctx, int16_t *out_total_w);

#ifdef __cplusplus
}
#endif

#endif /* RD_LAYOUT_H */
