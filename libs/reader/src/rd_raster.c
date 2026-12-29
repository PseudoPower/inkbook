#include "rd_internal.h"

/* 4x4 Bayer ordered threshold matrix matching libikb (0..15) */
static const uint8_t k_rd_bayer4[4][4] = {
    {  0u,  8u,  2u, 10u },
    { 12u,  4u, 14u,  6u },
    {  3u, 11u,  1u,  9u },
    { 15u,  7u, 13u,  5u }
};

/* UTF-8 bytes for "本章未缓存" */
static const char k_missing_chapter_utf8[] =
    "\xE6\x9C\xAC\xE7\xAB\xA0\xE6\x9C\xAA\xE7\xBC\x93\xE5\xAD\x98";

/* -------------------------------------------------------------------------
 * Decoded chapter image 4-slot LRU cache (design.md §8.4–§8.5)
 * ------------------------------------------------------------------------- */
void rd_image_cache_init(rd_image_cache_t *cache, const ikb_alloc_t *alloc) {
    if (cache == NULL) {
        return;
    }
    memset(cache, 0, sizeof(*cache));
    if (alloc != NULL) {
        cache->alloc = *alloc;
    }
}

void rd_image_cache_clear(rd_image_cache_t *cache) {
    if (cache == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < RD_IMAGE_CACHE_SLOTS; i++) {
        if (cache->slots[i].l8_pixels != NULL && cache->alloc.free != NULL) {
            cache->alloc.free(cache->alloc.ctx, cache->slots[i].l8_pixels);
        }
        memset(&cache->slots[i], 0, sizeof(cache->slots[i]));
    }
    cache->tick = 0u;
}

static const rd_image_cache_slot_t *image_cache_lookup(rd_image_cache_t *cache, uint16_t image_index) {
    if (cache == NULL) {
        return NULL;
    }
    for (uint32_t i = 0u; i < RD_IMAGE_CACHE_SLOTS; i++) {
        if (cache->slots[i].valid && cache->slots[i].image_index == image_index) {
            cache->slots[i].lru_tick = ++cache->tick;
            return &cache->slots[i];
        }
    }
    return NULL;
}

static const rd_image_cache_slot_t *image_cache_insert(rd_image_cache_t *cache,
                                                       uint16_t image_index,
                                                       uint16_t width, uint16_t height,
                                                       uint8_t src_fmt, uint16_t img_flags,
                                                       uint8_t *owned_l8, size_t byte_size) {
    if (cache == NULL || cache->alloc.free == NULL) {
        return NULL;
    }
    uint32_t victim = 0u;
    for (uint32_t i = 0u; i < RD_IMAGE_CACHE_SLOTS; i++) {
        if (!cache->slots[i].valid) {
            victim = i;
            break;
        }
        if (cache->slots[i].lru_tick < cache->slots[victim].lru_tick) {
            victim = i;
        }
    }
    if (cache->slots[victim].l8_pixels != NULL) {
        cache->alloc.free(cache->alloc.ctx, cache->slots[victim].l8_pixels);
    }
    cache->slots[victim].valid       = true;
    cache->slots[victim].image_index = image_index;
    cache->slots[victim].width       = width;
    cache->slots[victim].height      = height;
    cache->slots[victim].src_fmt     = src_fmt;
    cache->slots[victim].img_flags   = img_flags;
    cache->slots[victim].lru_tick    = ++cache->tick;
    cache->slots[victim].l8_pixels   = owned_l8;
    cache->slots[victim].byte_size   = byte_size;
    return &cache->slots[victim];
}

/* -------------------------------------------------------------------------
 * Placeholder / alt-text box emitter (shared by rd_render_page & fallback)
 * ------------------------------------------------------------------------- */
static void emit_centered_utf8_line(const rd_draw_ops_t *ops, void *ctx,
                                    const rd_face_t *face, uint8_t style_flags,
                                    int16_t box_x, int16_t box_y,
                                    uint16_t box_w, uint16_t box_h,
                                    const char *str, size_t str_len) {
    if (ops == NULL || ops->on_glyph_run == NULL || face == NULL || str == NULL || str_len == 0u) {
        return;
    }
    if ((int32_t)box_h < (int32_t)face->line_height / 2 || box_w <= 4u) {
        return;
    }

    rd_glyph_pos_t glyphs[16];
    uint16_t n = 0u;
    int32_t max_w = (int32_t)box_w - 6;
    if (max_w <= 0) {
        return;
    }

    int32_t cur_w = 0;
    size_t pos = 0u;
    const uint8_t *u8 = (const uint8_t *)str;
    while (pos < str_len && n < 16u) {
        uint32_t cp = 0u;
        size_t adv_b = rd_utf8_decode_one(u8 + pos, str_len - pos, &cp);
        if (adv_b == 0u) {
            break;
        }
        pos += adv_b;
        if (rd_is_default_ignorable(cp) || cp < 0x20u) {
            continue;
        }
        int16_t ga = (face->measure_advance != NULL) ? face->measure_advance(face->ctx, cp) : face->em_width;
        if (ga <= 0) ga = 8;
        if (cur_w + (int32_t)ga > max_w) {
            break;
        }
        glyphs[n].codepoint = cp;
        glyphs[n].x         = (int16_t)cur_w;
        cur_w += (int32_t)ga;
        n++;
    }

    if (n == 0u) {
        return;
    }

    int16_t start_x = (int16_t)((int32_t)box_x + ((int32_t)box_w - cur_w) / 2);
    int16_t base_y  = (int16_t)((int32_t)box_y + ((int32_t)box_h - (int32_t)face->line_height) / 2 + (int32_t)face->ascent);
    for (uint16_t i = 0u; i < n; i++) {
        glyphs[i].x = (int16_t)(start_x + glyphs[i].x);
    }
    ops->on_glyph_run(start_x, base_y, glyphs, n, face, style_flags, ctx);
}

void rd_emit_alt_box(const rd_draw_ops_t *ops, void *ctx,
                     const rd_font_t *font, uint16_t base_size_px,
                     int16_t x, int16_t y, uint16_t w, uint16_t h,
                     const char *alt, uint16_t alt_len, bool is_inline) {
    if (ops == NULL || w == 0u || h == 0u) {
        return;
    }
    if (ops->on_rect != NULL) {
        /* 0x33 dark gray is crisp in L8/I4 and quantizes to solid black 0x00 in I1 */
        ops->on_rect(x, y, w, h, 0x33u, false, ctx);
    }

    const char *label = alt;
    size_t label_len  = (size_t)alt_len;
    if ((label == NULL || label_len == 0u) && !is_inline) {
        label     = "[IMG]";
        label_len = 5u;
    }
    if (label != NULL && label_len > 0u && font != NULL) {
        uint8_t st_flags = is_inline ? (uint8_t)RD_STYLE_SUP : (uint8_t)RD_STYLE_NORMAL;
        const rd_face_t *face = rd_resolve_face(font, base_size_px, st_flags, 0u, NULL);
        if (face != NULL) {
            emit_centered_utf8_line(ops, ctx, face, st_flags, x, y, w, h, label, label_len);
        }
    }
}

/* -------------------------------------------------------------------------
 * Lower-tier page renderer via rd_shape_line() (design.md §8.4(1))
 * ------------------------------------------------------------------------- */
typedef struct {
    const rd_layout_t   *layout;
    const rd_font_t     *font;
    const rd_draw_ops_t *ops;
    void                *ops_ctx;
    const rd_face_t     *run_face;
    int16_t              run_baseline_y;
    uint8_t              run_style;
    uint16_t             run_count;
    rd_glyph_pos_t       run_glyphs[16]; /* 128 B on stack */

    /* Continuous underline / strikeout span trackers */
    bool                 ul_active;
    int16_t              ul_x0;
    int16_t              ul_x1;
    int16_t              ul_y;
    uint16_t             ul_h;

    bool                 st_active;
    int16_t              st_x0;
    int16_t              st_x1;
    int16_t              st_y;
    uint16_t             st_h;
} rd_render_line_ctx_t;

static void flush_glyph_run(rd_render_line_ctx_t *rc) {
    if (rc->run_count > 0u && rc->ops->on_glyph_run != NULL && rc->run_face != NULL) {
        rc->ops->on_glyph_run(rc->run_glyphs[0].x, rc->run_baseline_y,
                              rc->run_glyphs, rc->run_count,
                              rc->run_face, rc->run_style, rc->ops_ctx);
    }
    rc->run_count = 0u;
}

static void flush_ul(rd_render_line_ctx_t *rc) {
    if (rc->ul_active && rc->ul_x1 > rc->ul_x0 && rc->ops->on_rect != NULL) {
        rc->ops->on_rect(rc->ul_x0, rc->ul_y, (uint16_t)(rc->ul_x1 - rc->ul_x0),
                         rc->ul_h, 0x00u, true, rc->ops_ctx);
    }
    rc->ul_active = false;
}

static void flush_st(rd_render_line_ctx_t *rc) {
    if (rc->st_active && rc->st_x1 > rc->st_x0 && rc->ops->on_rect != NULL) {
        rc->ops->on_rect(rc->st_x0, rc->st_y, (uint16_t)(rc->st_x1 - rc->st_x0),
                         rc->st_h, 0x00u, true, rc->ops_ctx);
    }
    rc->st_active = false;
}

static void flush_all_line_runs(rd_render_line_ctx_t *rc) {
    flush_glyph_run(rc);
    flush_ul(rc);
    flush_st(rc);
}

static void render_shape_on_glyph(int16_t x, int16_t baseline_y, int16_t advance,
                                  uint32_t codepoint, const rd_face_t *face,
                                  uint8_t style_flags, void *ctx) {
    rd_render_line_ctx_t *rc = (rd_render_line_ctx_t *)ctx;
    uint16_t line_th = (uint16_t)((face->size_px >= 22u) ? ((face->size_px + 7u) / 14u) : 1u);
    if (line_th == 0u) line_th = 1u;

    /* Track continuous underline across runs & spaces */
    if ((style_flags & (uint8_t)RD_STYLE_UNDERLINE) != 0u && advance > 0) {
        int16_t uy = (int16_t)(baseline_y + 2);
        if (rc->ul_active && rc->ul_y == uy) {
            rc->ul_x1 = (int16_t)(x + advance);
        } else {
            flush_ul(rc);
            rc->ul_active = true;
            rc->ul_x0     = x;
            rc->ul_x1     = (int16_t)(x + advance);
            rc->ul_y      = uy;
            rc->ul_h      = line_th;
        }
    } else {
        flush_ul(rc);
    }

    /* Track continuous strikeout across runs & spaces */
    if ((style_flags & (uint8_t)RD_STYLE_STRIKE) != 0u && advance > 0) {
        int16_t sy = (int16_t)(baseline_y - ((int32_t)face->ascent * 35) / 100);
        if (rc->st_active && rc->st_y == sy) {
            rc->st_x1 = (int16_t)(x + advance);
        } else {
            flush_st(rc);
            rc->st_active = true;
            rc->st_x0     = x;
            rc->st_x1     = (int16_t)(x + advance);
            rc->st_y      = sy;
            rc->st_h      = line_th;
        }
    } else {
        flush_st(rc);
    }

    /* Spaces do not need bitmap glyph blitting */
    if (codepoint == 0x0020u || codepoint == 0x3000u) {
        return;
    }

    if (rc->run_count > 0u
        && (rc->run_face != face
            || rc->run_baseline_y != baseline_y
            || rc->run_style != style_flags
            || rc->run_count >= 16u)) {
        flush_glyph_run(rc);
    }

    rc->run_face                   = face;
    rc->run_baseline_y             = baseline_y;
    rc->run_style                  = style_flags;
    rc->run_glyphs[rc->run_count].codepoint = codepoint;
    rc->run_glyphs[rc->run_count].x         = x;
    rc->run_count++;
}

static void render_shape_on_inline_image(int16_t x, int16_t y, uint16_t draw_w, uint16_t draw_h,
                                         uint16_t image_index, const ikb_image_info_t *info,
                                         bool is_alt_placeholder, void *ctx) {
    rd_render_line_ctx_t *rc = (rd_render_line_ctx_t *)ctx;
    flush_all_line_runs(rc);

    if (is_alt_placeholder) {
        const char *alt = NULL;
        ikb_image_info_t tmp;
        (void)ikc_view_image(rc->layout->view, image_index, &tmp, &alt);
        rd_emit_alt_box(rc->ops, rc->ops_ctx, rc->font, rc->layout->cfg.base_size_px,
                        x, y, draw_w, draw_h, alt, info->alt_len, true);
    } else if (rc->ops->on_image != NULL) {
        rc->ops->on_image(x, y, draw_w, draw_h, image_index, info, rc->ops_ctx);
    }
}

static void emit_page_code_boxes(const rd_layout_t *layout, uint32_t i0, uint32_t i1,
                                 bool binary_decorations, const rd_draw_ops_t *ops, void *ctx) {
    if (ops->on_rect == NULL) {
        return;
    }
    uint32_t i = i0;
    while (i < i1) {
        if ((layout->items[i].flags & RD_ITEM_FLAG_CODE_BLOCK) == 0u) {
            i++;
            continue;
        }
        uint32_t c0 = i;
        uint32_t c1 = i;
        while (c1 + 1u < i1 && (layout->items[c1 + 1u].flags & RD_ITEM_FLAG_CODE_BLOCK) != 0u) {
            c1++;
        }

        int32_t bx0 = (int32_t)layout->items[c0].x - 6;
        int32_t bx1 = (int32_t)layout->cfg.viewport_w - (int32_t)layout->cfg.margin_right + 4;
        int32_t by0 = (int32_t)layout->items[c0].y - 4;
        int32_t by1 = (int32_t)layout->items[c1].y + (int32_t)layout->items[c1].h + 4;
        if (bx0 < 0) bx0 = 0;
        if (by0 < 0) by0 = 0;
        if (bx1 > (int32_t)layout->cfg.viewport_w) bx1 = (int32_t)layout->cfg.viewport_w;
        if (by1 > (int32_t)layout->cfg.viewport_h) by1 = (int32_t)layout->cfg.viewport_h;

        if (bx1 > bx0 && by1 > by0) {
            if (binary_decorations) {
                /* §8.3(2)#5: 1px fine border in I1 binary mode */
                ops->on_rect((int16_t)bx0, (int16_t)by0,
                             (uint16_t)(bx1 - bx0), (uint16_t)(by1 - by0),
                             0x00u, false, ctx);
            } else {
                /* §8.3(2)#5: 0xEC light gray fill in L8 / I4 */
                ops->on_rect((int16_t)bx0, (int16_t)by0,
                             (uint16_t)(bx1 - bx0), (uint16_t)(by1 - by0),
                             0xECu, true, ctx);
            }
        }
        i = c1 + 1u;
    }
}

static void emit_page_quote_bars(const rd_layout_t *layout, uint32_t i0, uint32_t i1,
                                 bool binary_decorations, const rd_draw_ops_t *ops, void *ctx) {
    if (ops->on_rect == NULL) {
        return;
    }
    uint8_t max_depth = 0u;
    for (uint32_t i = i0; i < i1; i++) {
        if (layout->items[i].quote_depth > max_depth) {
            max_depth = layout->items[i].quote_depth;
        }
    }
    if (max_depth == 0u) {
        return;
    }

    uint8_t bar_gray = binary_decorations ? 0x00u : 0x80u;
    for (uint8_t d = 1u; d <= max_depth; d++) {
        uint32_t i = i0;
        while (i < i1) {
            if (layout->items[i].quote_depth < d) {
                i++;
                continue;
            }
            uint32_t q0 = i;
            uint32_t q1 = i;
            while (q1 + 1u < i1 && layout->items[q1 + 1u].quote_depth >= d) {
                q1++;
            }
            int32_t bx = (int32_t)layout->cfg.margin_left
                       + ((int32_t)d - 1) * (int32_t)layout->normal_em_width
                       + (int32_t)layout->normal_em_width / 3;
            int32_t by0 = (int32_t)layout->items[q0].y;
            int32_t by1 = (int32_t)layout->items[q1].y + (int32_t)layout->items[q1].h;
            if (by1 > by0 && bx >= 0 && bx + 3 <= (int32_t)layout->cfg.viewport_w) {
                ops->on_rect((int16_t)bx, (int16_t)by0, 3u, (uint16_t)(by1 - by0),
                             bar_gray, true, ctx);
            }
            i = q1 + 1u;
        }
    }
}

ikb_err_t rd_render_page_ex(const rd_layout_t *layout, uint32_t page_index,
                            const rd_font_t *font, bool binary_decorations,
                            const rd_draw_ops_t *ops, void *ctx) {
    if (layout == NULL || layout->view == NULL || font == NULL || ops == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (page_index >= layout->page_count) {
        return IKB_ERR_NOT_FOUND;
    }

    uint32_t i0 = layout->page_starts[page_index];
    uint32_t i1 = layout->page_starts[page_index + 1u];

    emit_page_code_boxes(layout, i0, i1, binary_decorations, ops, ctx);
    emit_page_quote_bars(layout, i0, i1, binary_decorations, ops, ctx);

    rd_shape_cb_t scb;
    scb.on_glyph        = render_shape_on_glyph;
    scb.on_inline_image = render_shape_on_inline_image;

    rd_render_line_ctx_t rc;
    memset(&rc, 0, sizeof(rc));
    rc.layout  = layout;
    rc.font    = font;
    rc.ops     = ops;
    rc.ops_ctx = ctx;

    for (uint32_t i = i0; i < i1; i++) {
        const rd_item_t *it = &layout->items[i];
        if (it->kind == (uint8_t)RD_ITEM_TEXT_LINE) {
            rc.run_count = 0u;
            rc.ul_active = false;
            rc.st_active = false;
            ikb_err_t err = rd_shape_line(layout, it, font, &scb, &rc, NULL);
            flush_all_line_runs(&rc);
            if (err != IKB_OK) {
                return err;
            }
        } else if (it->kind == (uint8_t)RD_ITEM_HR) {
            if (ops->on_rect != NULL && it->w > 0) {
                uint16_t hh = (layout->normal_line_height >= 24) ? 2u : 1u;
                int16_t hy  = (int16_t)((int32_t)it->y + ((int32_t)it->h - (int32_t)hh) / 2);
                uint8_t gray = binary_decorations ? 0x00u : 0x55u;
                ops->on_rect(it->x, hy, (uint16_t)it->w, hh, gray, true, ctx);
            }
        } else if (it->kind == (uint8_t)RD_ITEM_BLOCK_IMAGE) {
            ikb_image_info_t img;
            const char *alt = NULL;
            if (ikc_view_image(layout->view, it->image_index, &img, &alt) == IKB_OK) {
                if ((it->flags & RD_ITEM_FLAG_ALT_BOX) != 0u
                    || img.pixel_fmt == (uint8_t)IKB_PIX_NONE) {
                    rd_emit_alt_box(ops, ctx, font, layout->cfg.base_size_px,
                                    it->x, it->y, (uint16_t)it->w, (uint16_t)it->h,
                                    alt, img.alt_len, false);
                } else if (ops->on_image != NULL) {
                    ops->on_image(it->x, it->y, (uint16_t)it->w, (uint16_t)it->h,
                                  it->image_index, &img, ctx);
                }
            }
        }
    }
    return IKB_OK;
}

ikb_err_t rd_render_page(const rd_layout_t *layout, uint32_t page_index,
                         const rd_font_t *font, const rd_draw_ops_t *ops, void *ctx) {
    return rd_render_page_ex(layout, page_index, font, false, ops, ctx);
}

ikb_err_t rd_render_missing_page(const rd_layout_cfg_t *cfg, const rd_font_t *font,
                                 const rd_draw_ops_t *ops, void *ctx) {
    if (cfg == NULL || font == NULL || ops == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    const rd_face_t *face = rd_resolve_face(font, cfg->base_size_px,
                                            (uint8_t)RD_STYLE_BOLD, 0u, NULL);
    if (face == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    int32_t bw = (int32_t)face->em_width * 8;
    int32_t bh = (int32_t)face->line_height * 3;
    if (bw > (int32_t)cfg->viewport_w - 16) bw = (int32_t)cfg->viewport_w - 16;
    if (bh > (int32_t)cfg->viewport_h - 16) bh = (int32_t)cfg->viewport_h - 16;
    if (bw <= 4 || bh <= 4) {
        return IKB_OK;
    }
    int16_t bx = (int16_t)(((int32_t)cfg->viewport_w - bw) / 2);
    int16_t by = (int16_t)(((int32_t)cfg->viewport_h - bh) / 2);
    if (ops->on_rect != NULL) {
        ops->on_rect(bx, by, (uint16_t)bw, (uint16_t)bh, 0x33u, false, ctx);
    }
    emit_centered_utf8_line(ops, ctx, face, (uint8_t)RD_STYLE_BOLD,
                            bx, by, (uint16_t)bw, (uint16_t)bh,
                            k_missing_chapter_utf8, sizeof(k_missing_chapter_utf8) - 1u);
    return IKB_OK;
}

/* -------------------------------------------------------------------------
 * Pure-integer software rasterizer for L8 / I4 / I1 framebuffers
 * (design.md §8.4(3))
 * ------------------------------------------------------------------------- */
static ikb_err_t validate_and_clear_fb(rd_fb_t *fb) {
    if (fb == NULL || fb->pixels == NULL || fb->width == 0u || fb->height == 0u) {
        return IKB_ERR_INVALID_ARG;
    }
    if (fb->fmt != IKB_PIX_L8 && fb->fmt != IKB_PIX_I4 && fb->fmt != IKB_PIX_I1) {
        return IKB_ERR_UNSUPPORTED;
    }
    uint16_t min_stride = 0u;
    ikb_err_t err = ikb_pixel_calc_stride(fb->fmt, fb->width, &min_stride);
    if (err != IKB_OK || fb->stride < min_stride) {
        return IKB_ERR_INVALID_ARG;
    }

    uint32_t bpp = ikb_pixel_bpp(fb->fmt);
    uint32_t used_bits = ((uint32_t)fb->width * bpp) & 7u;
    uint8_t tail_mask = (used_bits == 0u)
                      ? 0xFFu
                      : (uint8_t)~((1u << (8u - used_bits)) - 1u);

    for (uint16_t y = 0u; y < fb->height; y++) {
        uint8_t *row = fb->pixels + (size_t)y * (size_t)fb->stride;
        memset(row, 0xFF, (size_t)min_stride);
        if (used_bits != 0u) {
            row[min_stride - 1u] &= tail_mask;
        }
    }
    return IKB_OK;
}

static inline uint8_t fb_get_l8(const rd_fb_t *fb, uint16_t x, uint16_t y) {
    const uint8_t *row = fb->pixels + (size_t)y * (size_t)fb->stride;
    if (fb->fmt == IKB_PIX_L8) {
        return row[x];
    }
    if (fb->fmt == IKB_PIX_I4) {
        uint8_t b = row[x >> 1];
        uint8_t v = ((x & 1u) == 0u) ? (uint8_t)(b >> 4) : (uint8_t)(b & 0x0Fu);
        return (uint8_t)((v << 4) | v);
    }
    uint8_t bit = (uint8_t)((row[x >> 3] >> (7u - (x & 7u))) & 1u);
    return bit ? 0xFFu : 0x00u;
}

static inline void fb_set_l8_nearest(rd_fb_t *fb, uint16_t x, uint16_t y, uint8_t l8) {
    uint8_t *row = fb->pixels + (size_t)y * (size_t)fb->stride;
    if (fb->fmt == IKB_PIX_L8) {
        row[x] = l8;
        return;
    }
    if (fb->fmt == IKB_PIX_I4) {
        uint8_t q = (uint8_t)(((uint32_t)l8 + 8u) / 17u);
        if ((x & 1u) == 0u) {
            row[x >> 1] = (uint8_t)((row[x >> 1] & 0x0Fu) | (uint8_t)(q << 4));
        } else {
            row[x >> 1] = (uint8_t)((row[x >> 1] & 0xF0u) | (q & 0x0Fu));
        }
        return;
    }
    uint8_t mask = (uint8_t)(1u << (7u - (x & 7u)));
    if (l8 >= 128u) {
        row[x >> 3] |= mask;
    } else {
        row[x >> 3] = (uint8_t)(row[x >> 3] & (uint8_t)~mask);
    }
}

static inline void fb_set_l8_bayer4(rd_fb_t *fb, uint16_t x, uint16_t y, uint8_t l8) {
    if (fb->fmt == IKB_PIX_L8) {
        fb->pixels[(size_t)y * (size_t)fb->stride + x] = l8;
        return;
    }
    uint32_t step = (fb->fmt == IKB_PIX_I4) ? 17u : 255u;
    uint32_t q_lo = (uint32_t)l8 / step;
    uint32_t rem  = (uint32_t)l8 % step;
    uint32_t q    = q_lo;
    if (rem != 0u) {
        uint32_t b = (uint32_t)k_rd_bayer4[y & 3u][x & 3u];
        if (rem * 32u > (2u * b + 1u) * step) {
            q++;
        }
    }
    uint8_t *row = fb->pixels + (size_t)y * (size_t)fb->stride;
    if (fb->fmt == IKB_PIX_I4) {
        if ((x & 1u) == 0u) {
            row[x >> 1] = (uint8_t)((row[x >> 1] & 0x0Fu) | (uint8_t)(q << 4));
        } else {
            row[x >> 1] = (uint8_t)((row[x >> 1] & 0xF0u) | ((uint8_t)q & 0x0Fu));
        }
    } else {
        uint8_t mask = (uint8_t)(1u << (7u - (x & 7u)));
        if (q != 0u) {
            row[x >> 3] |= mask;
        } else {
            row[x >> 3] = (uint8_t)(row[x >> 3] & (uint8_t)~mask);
        }
    }
}

typedef struct {
    const rd_layout_t        *layout;
    const ikc_reader_t       *chapter;
    const rd_font_t          *font;
    const rd_image_decoder_t *decoder;
    rd_image_cache_t         *cache;
    const ikb_alloc_t        *alloc;
    rd_fb_t                  *fb;
    rd_clock_us_fn            clock_fn;
    void                     *clock_ctx;
    uint32_t                  image_decode_us;
} rd_raster_ctx_t;

static void raster_fill_rect_clipped(rd_fb_t *fb, int32_t x, int32_t y,
                                     int32_t w, int32_t h, uint8_t gray_l8) {
    if (w <= 0 || h <= 0) {
        return;
    }
    int32_t x0 = (x < 0) ? 0 : x;
    int32_t y0 = (y < 0) ? 0 : y;
    int32_t x1 = (x + w > (int32_t)fb->width) ? (int32_t)fb->width : (x + w);
    int32_t y1 = (y + h > (int32_t)fb->height) ? (int32_t)fb->height : (y + h);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    if (fb->fmt == IKB_PIX_L8) {
        size_t span = (size_t)(x1 - x0);
        for (int32_t py = y0; py < y1; py++) {
            memset(fb->pixels + (size_t)py * (size_t)fb->stride + (size_t)x0, gray_l8, span);
        }
        return;
    }

    for (int32_t py = y0; py < y1; py++) {
        for (int32_t px = x0; px < x1; px++) {
            fb_set_l8_nearest(fb, (uint16_t)px, (uint16_t)py, gray_l8);
        }
    }
}

static void raster_on_rect(int16_t x, int16_t y, uint16_t w, uint16_t h,
                           uint8_t gray_l8, bool filled, void *ctx) {
    rd_raster_ctx_t *rc = (rd_raster_ctx_t *)ctx;
    if (w == 0u || h == 0u) {
        return;
    }
    if (filled) {
        raster_fill_rect_clipped(rc->fb, (int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h, gray_l8);
        return;
    }
    raster_fill_rect_clipped(rc->fb, (int32_t)x, (int32_t)y, (int32_t)w, 1, gray_l8);
    raster_fill_rect_clipped(rc->fb, (int32_t)x, (int32_t)y + (int32_t)h - 1, (int32_t)w, 1, gray_l8);
    raster_fill_rect_clipped(rc->fb, (int32_t)x, (int32_t)y, 1, (int32_t)h, gray_l8);
    raster_fill_rect_clipped(rc->fb, (int32_t)x + (int32_t)w - 1, (int32_t)y, 1, (int32_t)h, gray_l8);
}

static inline uint8_t glyph_sample_alpha(const rd_glyph_t *gl, int32_t gx, int32_t gy) {
    if (gx < 0 || gx >= (int32_t)gl->width || gy < 0 || gy >= (int32_t)gl->height) {
        return 0u;
    }
    const uint8_t *row = gl->bitmap + (size_t)gy * (size_t)gl->stride;
    if (gl->is_a8 != 0u) {
        return row[gx];
    }
    uint8_t bit = (uint8_t)((row[(uint32_t)gx >> 3] >> (7u - ((uint32_t)gx & 7u))) & 1u);
    return bit ? 255u : 0u;
}

static void raster_on_glyph_run(int16_t x0, int16_t baseline_y,
                                const rd_glyph_pos_t *glyphs, uint16_t count,
                                const rd_face_t *face, uint8_t style_flags, void *ctx) {
    (void)x0;
    rd_raster_ctx_t *rc = (rd_raster_ctx_t *)ctx;
    if (face == NULL || face->get_glyph == NULL || glyphs == NULL) {
        return;
    }

    /* §8.2: 1px horizontal faux-bold when face lacks native RD_STYLE_BOLD */
    bool faux_bold = ((style_flags & (uint8_t)RD_STYLE_BOLD) != 0u)
                  && ((face->real_styles & (uint8_t)RD_STYLE_BOLD) == 0u);
    int32_t extra_w = faux_bold ? 1 : 0;

    for (uint16_t i = 0u; i < count; i++) {
        rd_glyph_t gl;
        memset(&gl, 0, sizeof(gl));
        if (!face->get_glyph(face->ctx, glyphs[i].codepoint, &gl)) {
            continue;
        }
        if (gl.bitmap == NULL || gl.width == 0u || gl.height == 0u) {
            continue;
        }

        int32_t dst_x0 = (int32_t)glyphs[i].x + (int32_t)gl.bearing_x;
        int32_t dst_y0 = (int32_t)baseline_y - (int32_t)gl.bearing_y;
        int32_t out_w  = (int32_t)gl.width + extra_w;
        int32_t out_h  = (int32_t)gl.height;

        int32_t py_min = (dst_y0 < 0) ? 0 : dst_y0;
        int32_t py_max = (dst_y0 + out_h > (int32_t)rc->fb->height)
                       ? (int32_t)rc->fb->height
                       : (dst_y0 + out_h);
        int32_t px_min = (dst_x0 < 0) ? 0 : dst_x0;
        int32_t px_max = (dst_x0 + out_w > (int32_t)rc->fb->width)
                       ? (int32_t)rc->fb->width
                       : (dst_x0 + out_w);

        for (int32_t py = py_min; py < py_max; py++) {
            int32_t gy = py - dst_y0;
            for (int32_t px = px_min; px < px_max; px++) {
                int32_t gx = px - dst_x0;
                uint8_t a = glyph_sample_alpha(&gl, gx, gy);
                if (faux_bold) {
                    uint8_t a_prev = glyph_sample_alpha(&gl, gx - 1, gy);
                    if (a_prev > a) {
                        a = a_prev;
                    }
                }
                if (a == 0u) {
                    continue;
                }
                if (rc->fb->fmt == IKB_PIX_I1) {
                    if (a >= 112u) {
                        fb_set_l8_nearest(rc->fb, (uint16_t)px, (uint16_t)py, 0u);
                    }
                } else {
                    uint8_t bg = fb_get_l8(rc->fb, (uint16_t)px, (uint16_t)py);
                    uint8_t blended = (uint8_t)(((uint32_t)bg * (255u - (uint32_t)a) + 127u) / 255u);
                    fb_set_l8_nearest(rc->fb, (uint16_t)px, (uint16_t)py, blended);
                }
            }
        }
    }
}

static void blit_l8_to_fb(rd_fb_t *fb, int16_t dst_x, int16_t dst_y,
                          const uint8_t *src_l8, uint16_t w, uint16_t h,
                          bool use_bayer) {
    int32_t x0 = (dst_x < 0) ? 0 : (int32_t)dst_x;
    int32_t y0 = (dst_y < 0) ? 0 : (int32_t)dst_y;
    int32_t x1 = ((int32_t)dst_x + (int32_t)w > (int32_t)fb->width)
               ? (int32_t)fb->width
               : ((int32_t)dst_x + (int32_t)w);
    int32_t y1 = ((int32_t)dst_y + (int32_t)h > (int32_t)fb->height)
               ? (int32_t)fb->height
               : ((int32_t)dst_y + (int32_t)h);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    if (fb->fmt == IKB_PIX_L8) {
        size_t copy_w = (size_t)(x1 - x0);
        for (int32_t py = y0; py < y1; py++) {
            int32_t sy = py - (int32_t)dst_y;
            int32_t sx0 = x0 - (int32_t)dst_x;
            memcpy(fb->pixels + (size_t)py * (size_t)fb->stride + (size_t)x0,
                   src_l8 + (size_t)sy * (size_t)w + (size_t)sx0,
                   copy_w);
        }
        return;
    }

    for (int32_t py = y0; py < y1; py++) {
        const uint8_t *srow = src_l8 + (size_t)(py - (int32_t)dst_y) * (size_t)w;
        for (int32_t px = x0; px < x1; px++) {
            uint8_t v = srow[px - (int32_t)dst_x];
            if (use_bayer) {
                fb_set_l8_bayer4(fb, (uint16_t)px, (uint16_t)py, v);
            } else {
                fb_set_l8_nearest(fb, (uint16_t)px, (uint16_t)py, v);
            }
        }
    }
}

static void blit_nearest_l8_to_fb(rd_fb_t *fb, int16_t dst_x, int16_t dst_y,
                                  uint16_t draw_w, uint16_t draw_h,
                                  const uint8_t *src_l8, uint16_t src_w, uint16_t src_h) {
    if (src_l8 == NULL || src_w == 0u || src_h == 0u || draw_w == 0u || draw_h == 0u) {
        return;
    }
    int32_t x0 = (dst_x < 0) ? 0 : (int32_t)dst_x;
    int32_t y0 = (dst_y < 0) ? 0 : (int32_t)dst_y;
    int32_t x1 = ((int32_t)dst_x + (int32_t)draw_w > (int32_t)fb->width)
               ? (int32_t)fb->width
               : ((int32_t)dst_x + (int32_t)draw_w);
    int32_t y1 = ((int32_t)dst_y + (int32_t)draw_h > (int32_t)fb->height)
               ? (int32_t)fb->height
               : ((int32_t)dst_y + (int32_t)draw_h);

    for (int32_t py = y0; py < y1; py++) {
        uint32_t dy = (uint32_t)(py - (int32_t)dst_y);
        uint32_t sy = (dy * (uint32_t)src_h) / (uint32_t)draw_h;
        if (sy >= (uint32_t)src_h) sy = (uint32_t)src_h - 1u;
        const uint8_t *srow = src_l8 + (size_t)sy * (size_t)src_w;
        for (int32_t px = x0; px < x1; px++) {
            uint32_t dx = (uint32_t)(px - (int32_t)dst_x);
            uint32_t sx = (dx * (uint32_t)src_w) / (uint32_t)draw_w;
            if (sx >= (uint32_t)src_w) sx = (uint32_t)src_w - 1u;
            fb_set_l8_nearest(fb, (uint16_t)px, (uint16_t)py, srow[sx]);
        }
    }
}

static ikb_err_t decode_chapter_image_l8(rd_raster_ctx_t *rc,
                                         const ikb_image_info_t *info,
                                         uint16_t want_w, uint16_t want_h,
                                         const ikb_alloc_t *mem_alloc,
                                         uint8_t **out_l8,
                                         uint16_t *out_w, uint16_t *out_h,
                                         size_t *out_bytes) {
    if (rc->chapter == NULL || mem_alloc == NULL || mem_alloc->alloc == NULL || mem_alloc->free == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    if (ikb_pixel_fmt_is_native((ikb_pixel_fmt_t)info->pixel_fmt)) {
        size_t sz = 0u;
        if (!rd_mul_size((size_t)info->enc_w, (size_t)info->enc_h, &sz) || sz == 0u) {
            return IKB_ERR_FORMAT;
        }
        uint8_t *buf = (uint8_t *)mem_alloc->alloc(mem_alloc->ctx, sz);
        if (buf == NULL) {
            return IKB_ERR_NOMEM;
        }
        ikb_err_t err = ikc_decode_image(rc->chapter, info, rc->alloc,
                                         IKB_PIX_L8, IKB_DITHER_NONE, buf, sz);
        if (err != IKB_OK) {
            mem_alloc->free(mem_alloc->ctx, buf);
            return err;
        }
        *out_l8    = buf;
        *out_w     = info->enc_w;
        *out_h     = info->enc_h;
        *out_bytes = sz;
        return IKB_OK;
    }

    if (info->pixel_fmt == (uint8_t)IKB_PIX_JPEG || info->pixel_fmt == (uint8_t)IKB_PIX_PNG) {
        if (rc->decoder == NULL || rc->decoder->decode == NULL || info->data_size == 0u) {
            return IKB_ERR_UNSUPPORTED;
        }
        uint8_t *blob = (uint8_t *)rc->alloc->alloc(rc->alloc->ctx, (size_t)info->data_size);
        if (blob == NULL) {
            return IKB_ERR_NOMEM;
        }
        ikb_err_t err = ikc_read_image_blob(rc->chapter, info, blob, (size_t)info->data_size);
        if (err != IKB_OK) {
            rc->alloc->free(rc->alloc->ctx, blob);
            return err;
        }

        rd_bitmap_t bmp;
        memset(&bmp, 0, sizeof(bmp));
        err = rc->decoder->decode(rc->decoder->ctx, info, blob, (size_t)info->data_size,
                                  want_w, want_h, &bmp);
        rc->alloc->free(rc->alloc->ctx, blob);
        if (err != IKB_OK) {
            return err;
        }
        if (bmp.pixels == NULL || bmp.width == 0u || bmp.height == 0u || bmp.stride < bmp.width) {
            if (rc->decoder->release != NULL) {
                rc->decoder->release(rc->decoder->ctx, &bmp);
            }
            return IKB_ERR_FORMAT;
        }

        size_t sz = 0u;
        if (!rd_mul_size((size_t)bmp.width, (size_t)bmp.height, &sz)) {
            if (rc->decoder->release != NULL) {
                rc->decoder->release(rc->decoder->ctx, &bmp);
            }
            return IKB_ERR_LIMIT;
        }
        uint8_t *buf = (uint8_t *)mem_alloc->alloc(mem_alloc->ctx, sz);
        if (buf == NULL) {
            if (rc->decoder->release != NULL) {
                rc->decoder->release(rc->decoder->ctx, &bmp);
            }
            return IKB_ERR_NOMEM;
        }
        uint16_t bw = bmp.width;
        uint16_t bh = bmp.height;
        for (uint16_t y = 0u; y < bh; y++) {
            memcpy(buf + (size_t)y * (size_t)bw,
                   bmp.pixels + (size_t)y * (size_t)bmp.stride,
                   (size_t)bw);
        }
        if (rc->decoder->release != NULL) {
            rc->decoder->release(rc->decoder->ctx, &bmp);
        }
        *out_l8    = buf;
        *out_w     = bw;
        *out_h     = bh;
        *out_bytes = sz;
        return IKB_OK;
    }

    return IKB_ERR_UNSUPPORTED;
}

static void raster_fallback_alt(rd_raster_ctx_t *rc,
                                int16_t x, int16_t y, uint16_t draw_w, uint16_t draw_h,
                                uint16_t image_index, const ikb_image_info_t *info) {
    const char *alt = NULL;
    ikb_image_info_t tmp;
    (void)ikc_view_image(rc->layout->view, image_index, &tmp, &alt);
    bool is_inline = (info->flags & IKB_IMG_FLAG_IS_INLINE) != 0u;

    rd_draw_ops_t ops;
    ops.on_glyph_run = raster_on_glyph_run;
    ops.on_rect      = raster_on_rect;
    ops.on_image     = NULL;
    rd_emit_alt_box(&ops, rc, rc->font, rc->layout->cfg.base_size_px,
                    x, y, draw_w, draw_h, alt, info->alt_len, is_inline);
}

static void raster_on_image(int16_t x, int16_t y, uint16_t draw_w, uint16_t draw_h,
                            uint16_t image_index, const ikb_image_info_t *info, void *ctx) {
    rd_raster_ctx_t *rc = (rd_raster_ctx_t *)ctx;
    if (draw_w == 0u || draw_h == 0u || info == NULL) {
        return;
    }

    const uint8_t *src_l8 = NULL;
    uint16_t src_w = 0u;
    uint16_t src_h = 0u;
    uint8_t *temp_l8 = NULL;

    const rd_image_cache_slot_t *cached = image_cache_lookup(rc->cache, image_index);
    if (cached != NULL) {
        src_l8 = cached->l8_pixels;
        src_w  = cached->width;
        src_h  = cached->height;
    } else {
        const ikb_alloc_t *owner_alloc = (rc->cache != NULL && rc->cache->alloc.alloc != NULL)
                                       ? &rc->cache->alloc
                                       : rc->alloc;
        if (owner_alloc == NULL || owner_alloc->alloc == NULL) {
            raster_fallback_alt(rc, x, y, draw_w, draw_h, image_index, info);
            return;
        }

        uint64_t t0 = (rc->clock_fn != NULL) ? rc->clock_fn(rc->clock_ctx) : 0ull;
        uint8_t *decoded = NULL;
        size_t decoded_bytes = 0u;
        ikb_err_t err = decode_chapter_image_l8(rc, info, draw_w, draw_h, owner_alloc,
                                                &decoded, &src_w, &src_h, &decoded_bytes);
        if (rc->clock_fn != NULL) {
            uint64_t t1 = rc->clock_fn(rc->clock_ctx);
            if (t1 >= t0) {
                rc->image_decode_us += (uint32_t)(t1 - t0);
            }
        }

        if (err != IKB_OK || decoded == NULL) {
            /* §6.1: single-image CRC or decode failure renders alt box without aborting page */
            raster_fallback_alt(rc, x, y, draw_w, draw_h, image_index, info);
            return;
        }

        if (rc->cache != NULL && rc->cache->alloc.alloc != NULL) {
            cached = image_cache_insert(rc->cache, image_index, src_w, src_h,
                                        info->pixel_fmt, info->flags, decoded, decoded_bytes);
            src_l8 = cached->l8_pixels;
        } else {
            temp_l8 = decoded;
            src_l8  = decoded;
        }
    }

    bool is_dithered = (info->flags & IKB_IMG_FLAG_DITHERED) != 0u;

    /* Scaling & anti-moiré rules (design.md §8.4(3)):
     * - 1:1 (src == draw): direct copy (no extra Bayer when DITHERED, Bayer4 otherwise).
     * - DITHERED & (src != draw): box-area average to L8 to dissolve source dither,
     *   then re-quantize with 4x4 Bayer!
     * - Non-DITHERED I1 & (src != draw): integer nearest-neighbor.
     * - Non-DITHERED L8/I4/I2/JPEG/PNG & (src != draw): box average for >= 2x downscale,
     *   integer bilinear for < 2x downscale or upscale, then 4x4 Bayer! */
    if (src_w == draw_w && src_h == draw_h) {
        blit_l8_to_fb(rc->fb, x, y, src_l8, draw_w, draw_h, !is_dithered);
    } else if (!is_dithered && info->pixel_fmt == (uint8_t)IKB_PIX_I1) {
        blit_nearest_l8_to_fb(rc->fb, x, y, draw_w, draw_h, src_l8, src_w, src_h);
    } else {
        size_t scaled_sz = 0u;
        uint8_t *scaled = NULL;
        if (rc->alloc != NULL && rc->alloc->alloc != NULL
            && rd_mul_size((size_t)draw_w, (size_t)draw_h, &scaled_sz)) {
            scaled = (uint8_t *)rc->alloc->alloc(rc->alloc->ctx, scaled_sz);
        }
        if (scaled != NULL) {
            bool use_box = is_dithered
                        || ((uint32_t)src_w >= (uint32_t)draw_w * 2u)
                        || ((uint32_t)src_h >= (uint32_t)draw_h * 2u);
            ikb_err_t sc_err = use_box
                             ? ikb_pixel_scale_box_l8(src_l8, src_w, src_h, src_w,
                                                      scaled, draw_w, draw_h, draw_w)
                             : ikb_pixel_scale_bilinear_l8(src_l8, src_w, src_h, src_w,
                                                           scaled, draw_w, draw_h, draw_w);
            if (sc_err == IKB_OK) {
                blit_l8_to_fb(rc->fb, x, y, scaled, draw_w, draw_h, true);
            } else {
                blit_nearest_l8_to_fb(rc->fb, x, y, draw_w, draw_h, src_l8, src_w, src_h);
            }
            rc->alloc->free(rc->alloc->ctx, scaled);
        } else {
            blit_nearest_l8_to_fb(rc->fb, x, y, draw_w, draw_h, src_l8, src_w, src_h);
        }
    }

    if (temp_l8 != NULL && rc->alloc != NULL && rc->alloc->free != NULL) {
        rc->alloc->free(rc->alloc->ctx, temp_l8);
    }
}

ikb_err_t rd_raster_page(const rd_layout_t *layout, uint32_t page_index,
                         const ikc_reader_t *chapter, const rd_font_t *font,
                         const rd_image_decoder_t *decoder,
                         rd_image_cache_t *cache,
                         const ikb_alloc_t *scratch_alloc,
                         rd_fb_t *fb, uint32_t *out_image_decode_us,
                         rd_clock_us_fn clock_fn, void *clock_ctx) {
    if (layout == NULL || font == NULL || fb == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (page_index >= layout->page_count) {
        return IKB_ERR_NOT_FOUND;
    }
    ikb_err_t err = validate_and_clear_fb(fb);
    if (err != IKB_OK) {
        return err;
    }

    const ikb_alloc_t *eff_alloc = (scratch_alloc != NULL && scratch_alloc->alloc != NULL)
                                 ? scratch_alloc
                                 : &layout->alloc;

    rd_raster_ctx_t rc;
    memset(&rc, 0, sizeof(rc));
    rc.layout    = layout;
    rc.chapter   = chapter;
    rc.font      = font;
    rc.decoder   = decoder;
    rc.cache     = cache;
    rc.alloc     = eff_alloc;
    rc.fb        = fb;
    rc.clock_fn  = clock_fn;
    rc.clock_ctx = clock_ctx;

    rd_draw_ops_t ops;
    ops.on_glyph_run = raster_on_glyph_run;
    ops.on_rect      = raster_on_rect;
    ops.on_image     = raster_on_image;

    err = rd_render_page_ex(layout, page_index, font, (fb->fmt == IKB_PIX_I1), &ops, &rc);
    if (out_image_decode_us != NULL) {
        *out_image_decode_us = rc.image_decode_us;
    }
    return err;
}

ikb_err_t rd_raster_missing_page(const rd_layout_cfg_t *cfg, const rd_font_t *font,
                                 rd_fb_t *fb) {
    if (cfg == NULL || font == NULL || fb == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    ikb_err_t err = validate_and_clear_fb(fb);
    if (err != IKB_OK) {
        return err;
    }

    rd_raster_ctx_t rc;
    memset(&rc, 0, sizeof(rc));
    rc.font = font;
    rc.fb   = fb;

    rd_draw_ops_t ops;
    ops.on_glyph_run = raster_on_glyph_run;
    ops.on_rect      = raster_on_rect;
    ops.on_image     = NULL;
    return rd_render_missing_page(cfg, font, &ops, &rc);
}
