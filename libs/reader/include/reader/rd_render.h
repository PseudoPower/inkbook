#ifndef RD_RENDER_H
#define RD_RENDER_H

#include "reader/rd_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Lower-tier draw primitive callbacks (design.md §8.4(1))
 * ------------------------------------------------------------------------- */
typedef struct {
    void (*on_glyph_run)(int16_t x0, int16_t baseline_y,
                         const rd_glyph_pos_t *glyphs, uint16_t count,
                         const rd_face_t *face, uint8_t style_flags, void *ctx);
    void (*on_rect)(int16_t x, int16_t y, uint16_t w, uint16_t h,
                    uint8_t gray_l8, bool filled, void *ctx);
    void (*on_image)(int16_t x, int16_t y, uint16_t draw_w, uint16_t draw_h,
                     uint16_t image_index, const ikb_image_info_t *info, void *ctx);
} rd_draw_ops_t;

/* -------------------------------------------------------------------------
 * Host JPEG/PNG image decoder injection (design.md §8.4(2))
 * ------------------------------------------------------------------------- */
typedef struct {
    uint8_t *pixels; /* L8 grayscale */
    uint16_t width;
    uint16_t height;
    uint16_t stride;
} rd_bitmap_t;

typedef struct {
    ikb_err_t (*decode)(void *ctx, const ikb_image_info_t *info,
                        const uint8_t *blob, size_t blob_len,
                        uint16_t want_w, uint16_t want_h, rd_bitmap_t *out);
    void      (*release)(void *ctx, rd_bitmap_t *bmp);
    void     *ctx;
} rd_image_decoder_t;

/* -------------------------------------------------------------------------
 * Software rasterizer framebuffer & 4-slot chapter image LRU cache
 * (design.md §8.4(3), §8.5)
 * ------------------------------------------------------------------------- */
typedef struct {
    uint8_t        *pixels;
    uint16_t        width;
    uint16_t        height;
    uint16_t        stride;
    ikb_pixel_fmt_t fmt; /* IKB_PIX_L8, IKB_PIX_I4, or IKB_PIX_I1 */
} rd_fb_t;

#define RD_IMAGE_CACHE_SLOTS 4u

typedef struct {
    bool     valid;
    uint16_t image_index;
    uint16_t width;
    uint16_t height;
    uint8_t  src_fmt;
    uint16_t img_flags;
    uint32_t lru_tick;
    uint8_t *l8_pixels;
    size_t   byte_size;
} rd_image_cache_slot_t;

typedef struct {
    ikb_alloc_t           alloc;
    uint32_t              tick;
    rd_image_cache_slot_t slots[RD_IMAGE_CACHE_SLOTS];
} rd_image_cache_t;

void rd_image_cache_init(rd_image_cache_t *cache, const ikb_alloc_t *alloc);
void rd_image_cache_clear(rd_image_cache_t *cache);

/* Emit draw primitives for page_index via rd_shape_line() */
ikb_err_t rd_render_page(const rd_layout_t *layout, uint32_t page_index,
                         const rd_font_t *font, const rd_draw_ops_t *ops, void *ctx);

/* Software rasterize page_index into L8 / I4 / I1 framebuffer */
ikb_err_t rd_raster_page(const rd_layout_t *layout, uint32_t page_index,
                         const ikc_reader_t *chapter, const rd_font_t *font,
                         const rd_image_decoder_t *decoder,
                         rd_image_cache_t *cache,
                         const ikb_alloc_t *scratch_alloc,
                         rd_fb_t *fb, uint32_t *out_image_decode_us,
                         rd_clock_us_fn clock_fn, void *clock_ctx);

/* Render / rasterize a missing-chapter placeholder page ("本章未缓存") */
ikb_err_t rd_render_missing_page(const rd_layout_cfg_t *cfg, const rd_font_t *font,
                                 const rd_draw_ops_t *ops, void *ctx);
ikb_err_t rd_raster_missing_page(const rd_layout_cfg_t *cfg, const rd_font_t *font,
                                 rd_fb_t *fb);

#ifdef __cplusplus
}
#endif

#endif /* RD_RENDER_H */
