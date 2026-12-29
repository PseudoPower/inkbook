#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "SDL.h"

#include "font_builtin.h"
#include "font_ttf.h"
#include "ikb/ikb_book.h"
#include "ikb/ikb_chapter.h"
#include "ikb/ikb_codec.h"
#include "ikb_stdio.h"
#include "image_stb.h"
#include "reader/rd_layout.h"
#include "reader/rd_render.h"
#include "reader/rd_session.h"

/* -------------------------------------------------------------------------
 * Constants & UI modal definitions (design.md §9.2)
 * ------------------------------------------------------------------------- */
#define IKB_READER_DEFAULT_SIZE_PX  28u
#define IKB_READER_DEFAULT_WIDTH    684u
#define IKB_READER_DEFAULT_HEIGHT   1216u
#define IKB_READER_MIN_ZOOM_PX      12u
#define IKB_READER_MAX_ZOOM_PX      72u
#define IKB_READER_ZOOM_STEP_PX     2u

typedef enum {
    APP_MODAL_NONE      = 0,
    APP_MODAL_TOC       = 1,
    APP_MODAL_FOOTNOTES = 2
} app_modal_t;

typedef struct {
    uint32_t chapter_index;
    uint32_t text_offset;
    uint8_t  level;
    uint8_t  flags;
    char    *title;
    uint16_t title_len;
} app_toc_item_t;

typedef struct {
    char    *text;
    uint16_t len;
    int16_t  indent_px;
    bool     is_first_line;
} app_fn_line_t;

typedef struct {
    uint32_t *pixels;
    uint16_t  width;
    uint16_t  height;
} argb_surface_t;

typedef struct {
    int32_t card_x;
    int32_t card_y;
    int32_t card_w;
    int32_t card_h;
    int32_t list_x;
    int32_t list_y;
    int32_t list_w;
    int32_t list_h;
    int32_t row_h;
    uint32_t visible_rows;
} modal_geom_t;

/* -------------------------------------------------------------------------
 * Clock & CLI parsing helpers
 * ------------------------------------------------------------------------- */
static uint64_t monotonic_clock_us(void *ctx) {
    (void)ctx;
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ull;
    }
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void print_usage(FILE *out) {
    fprintf(out,
        "Usage: ikb-reader <book.ikb|.ikc> [options]\n"
        "\n"
        "Options:\n"
        "  --font <path.ttf>   TTF/OTF font path (falls back to built-in bitmap font)\n"
        "  --size <PX>         Base font size in px (default: 28)\n"
        "  --width <W>         E-Ink viewport width in px (default: 684)\n"
        "  --height <H>        E-Ink viewport height in px (default: 1216)\n"
        "  --scale <FLOAT>     Desktop window scale factor 0.25..4.0 (default: 1.0)\n"
        "  --chapter <IDX>     Initial 0-based chapter index (default: 0)\n"
        "  --page <P>          Initial 0-based page index (default: 0)\n"
        "  --fmt <l8|i4|i1>    Initial framebuffer pixel format (default: i4)\n"
        "  -h, --help          Show this help message and exit\n"
        "\n"
        "Interactive Controls:\n"
        "  Left/Right, PgUp/PgDn, Space, Click L/R 1/3 : Turn pages (cross-chapter)\n"
        "  T                                           : Toggle multi-level TOC overlay\n"
        "  + / - (= / -)                               : Dynamic font size +/- 2px [12..72]\n"
        "  I                                           : Cycle image mode (All/Inline/Alt/Hidden)\n"
        "  N                                           : Toggle current page footnotes overlay\n"
        "  B                                           : Cycle framebuffer bit-depth (L8/I4/I1)\n"
        "  G                                           : Toggle debug layout boxes & timing HUD\n"
        "  Q / Esc                                     : Close active modal or quit\n");
}

static bool parse_u32_arg(const char *s, uint32_t *out) {
    if (s == NULL || *s == '\0') {
        return false;
    }
    char *endp = NULL;
    unsigned long v = strtoul(s, &endp, 0);
    if (endp == s || *endp != '\0' || v > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool parse_scale_arg(const char *s, double *out) {
    if (s == NULL || *s == '\0') {
        return false;
    }
    char *endp = NULL;
    double v = strtod(s, &endp);
    if (endp == s || *endp != '\0' || !(v > 0.0)) {
        return false;
    }
    if (v < 0.25) {
        v = 0.25;
    } else if (v > 4.0) {
        v = 4.0;
    }
    *out = v;
    return true;
}

static const char *path_basename(const char *path) {
    if (path == NULL) {
        return "InkBook";
    }
    const char *slash = strrchr(path, '/');
    return (slash != NULL && slash[1] != '\0') ? (slash + 1) : path;
}

static const char *fmt_label(ikb_pixel_fmt_t fmt) {
    switch (fmt) {
        case IKB_PIX_L8: return "L8";
        case IKB_PIX_I4: return "I4";
        case IKB_PIX_I1: return "I1";
        default:         return "?";
    }
}

static const char *img_mode_label(uint8_t mode) {
    switch (mode) {
        case (uint8_t)RD_IMAGE_ALL:         return "ALL";
        case (uint8_t)RD_IMAGE_INLINE_ONLY: return "INLINE";
        case (uint8_t)RD_IMAGE_ALT_ONLY:    return "ALT";
        case (uint8_t)RD_IMAGE_HIDDEN:      return "HIDDEN";
        default:                            return "?";
    }
}

/* -------------------------------------------------------------------------
 * Strict UTF-8 decoder & default-ignorable filter for UI overlay rendering
 * ------------------------------------------------------------------------- */
static size_t app_utf8_decode(const char *s, size_t len, uint32_t *out_cp) {
    if (len == 0u) {
        return 0u;
    }
    const uint8_t *p = (const uint8_t *)s;
    uint8_t b0 = p[0];
    if (b0 < 0x80u) {
        *out_cp = (uint32_t)b0;
        return 1u;
    }
    if (b0 < 0xC2u) {
        *out_cp = 0xFFFDu;
        return 1u;
    }
    if (b0 < 0xE0u) {
        if (len < 2u || (p[1] & 0xC0u) != 0x80u) {
            *out_cp = 0xFFFDu;
            return 1u;
        }
        *out_cp = (((uint32_t)b0 & 0x1Fu) << 6) | ((uint32_t)p[1] & 0x3Fu);
        return 2u;
    }
    if (b0 < 0xF0u) {
        if (len < 3u || (p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u) {
            *out_cp = 0xFFFDu;
            return 1u;
        }
        uint32_t cp = (((uint32_t)b0 & 0x0Fu) << 12)
                    | (((uint32_t)p[1] & 0x3Fu) << 6)
                    | ((uint32_t)p[2] & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            *out_cp = 0xFFFDu;
            return 1u;
        }
        *out_cp = cp;
        return 3u;
    }
    if (b0 <= 0xF4u) {
        if (len < 4u || (p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u || (p[3] & 0xC0u) != 0x80u) {
            *out_cp = 0xFFFDu;
            return 1u;
        }
        uint32_t cp = (((uint32_t)b0 & 0x07u) << 18)
                    | (((uint32_t)p[1] & 0x3Fu) << 12)
                    | (((uint32_t)p[2] & 0x3Fu) << 6)
                    | ((uint32_t)p[3] & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) {
            *out_cp = 0xFFFDu;
            return 1u;
        }
        *out_cp = cp;
        return 4u;
    }
    *out_cp = 0xFFFDu;
    return 1u;
}

static bool app_is_ignorable_cp(uint32_t cp) {
    return (cp >= 0x200Bu && cp <= 0x200Fu)
        || (cp >= 0x2060u && cp <= 0x2064u)
        || cp == 0xFEFFu
        || (cp >= 0xFE00u && cp <= 0xFE0Fu)
        || cp == 0x00ADu;
}

/* -------------------------------------------------------------------------
 * Book metadata & TOC loading callbacks (for .ikb containers)
 * ------------------------------------------------------------------------- */
typedef struct {
    char *title;
} meta_load_ctx_t;

static bool on_book_meta_cb(uint16_t tag, const uint8_t *val, uint16_t slice_len,
                            uint16_t total_len, bool truncated, void *ctx) {
    (void)total_len;
    (void)truncated;
    meta_load_ctx_t *mc = (meta_load_ctx_t *)ctx;
    if (tag == (uint16_t)IKB_META_TITLE && mc->title == NULL && slice_len > 0u) {
        mc->title = (char *)malloc((size_t)slice_len + 1u);
        if (mc->title != NULL) {
            memcpy(mc->title, val, (size_t)slice_len);
            mc->title[slice_len] = '\0';
        }
    }
    return true;
}

typedef struct {
    app_toc_item_t *items;
    uint32_t        count;
    uint32_t        cap;
    bool            oom;
} toc_load_ctx_t;

static bool on_book_toc_cb(uint32_t toc_index, const ikb_toc_entry_t *entry,
                           const char *title, uint16_t slice_len, bool truncated, void *ctx) {
    (void)toc_index;
    (void)truncated;
    toc_load_ctx_t *tc = (toc_load_ctx_t *)ctx;
    if (tc->oom) {
        return false;
    }
    if (tc->count >= tc->cap) {
        uint32_t ncap = (tc->cap == 0u) ? 32u : tc->cap * 2u;
        app_toc_item_t *nitems = (app_toc_item_t *)realloc(tc->items, (size_t)ncap * sizeof(app_toc_item_t));
        if (nitems == NULL) {
            tc->oom = true;
            return false;
        }
        tc->items = nitems;
        tc->cap   = ncap;
    }

    char *tcopy = (char *)malloc((size_t)slice_len + 1u);
    if (tcopy == NULL) {
        tc->oom = true;
        return false;
    }
    if (slice_len > 0u) {
        memcpy(tcopy, title, (size_t)slice_len);
    }
    tcopy[slice_len] = '\0';

    app_toc_item_t *dst = &tc->items[tc->count++];
    dst->chapter_index = entry->chapter_index;
    dst->text_offset   = entry->text_offset;
    dst->level         = entry->level;
    dst->flags         = entry->flags;
    dst->title         = tcopy;
    dst->title_len     = slice_len;
    return true;
}

static void free_toc_items(app_toc_item_t *items, uint32_t count) {
    if (items == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < count; i++) {
        free(items[i].title);
    }
    free(items);
}

/* -------------------------------------------------------------------------
 * ARGB8888 2D drawing & rd_font_t UTF-8 overlay text renderer
 * ------------------------------------------------------------------------- */
static inline uint32_t gray_to_argb(uint8_t g) {
    uint32_t v = (uint32_t)g;
    return 0xFF000000u | (v << 16) | (v << 8) | v;
}

static void surf_fill_rect(argb_surface_t *s, int32_t x, int32_t y,
                           int32_t w, int32_t h, uint32_t argb) {
    if (w <= 0 || h <= 0) {
        return;
    }
    int32_t x0 = (x < 0) ? 0 : x;
    int32_t y0 = (y < 0) ? 0 : y;
    int32_t x1 = (x + w > (int32_t)s->width) ? (int32_t)s->width : (x + w);
    int32_t y1 = (y + h > (int32_t)s->height) ? (int32_t)s->height : (y + h);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    for (int32_t py = y0; py < y1; py++) {
        uint32_t *row = s->pixels + (size_t)py * (size_t)s->width;
        for (int32_t px = x0; px < x1; px++) {
            row[px] = argb;
        }
    }
}

static void surf_dim_backdrop(argb_surface_t *s) {
    size_t total = (size_t)s->width * (size_t)s->height;
    for (size_t i = 0u; i < total; i++) {
        uint32_t g = s->pixels[i] & 0xFFu;
        /* Soft E-Ink wash toward mid-light gray so modal card pops cleanly */
        uint32_t dg = (g * 3u + 0xB0u * 2u) / 5u;
        s->pixels[i] = 0xFF000000u | (dg << 16) | (dg << 8) | dg;
    }
}

static void surf_stroke_rect(argb_surface_t *s, int32_t x, int32_t y,
                             int32_t w, int32_t h, int32_t thick, uint32_t argb) {
    if (w <= 0 || h <= 0 || thick <= 0) {
        return;
    }
    surf_fill_rect(s, x, y, w, thick, argb);
    surf_fill_rect(s, x, y + h - thick, w, thick, argb);
    surf_fill_rect(s, x, y, thick, h, argb);
    surf_fill_rect(s, x + w - thick, y, thick, h, argb);
}

static void surf_stroke_dashed_rect(argb_surface_t *s, int32_t x, int32_t y,
                                    int32_t w, int32_t h,
                                    uint32_t on_len, uint32_t off_len,
                                    int32_t thick, uint32_t argb) {
    if (w <= 0 || h <= 0 || on_len == 0u || thick <= 0) {
        return;
    }
    uint32_t period = on_len + off_len;
    for (int32_t dx = 0; dx < w; dx++) {
        if (((uint32_t)dx % period) < on_len) {
            surf_fill_rect(s, x + dx, y, 1, thick, argb);
            if (h > thick) {
                surf_fill_rect(s, x + dx, y + h - thick, 1, thick, argb);
            }
        }
    }
    for (int32_t dy = 0; dy < h; dy++) {
        if (((uint32_t)dy % period) < on_len) {
            surf_fill_rect(s, x, y + dy, thick, 1, argb);
            if (w > thick) {
                surf_fill_rect(s, x + w - thick, y + dy, thick, 1, argb);
            }
        }
    }
}

static const rd_face_t *resolve_ui_face(const rd_font_t *font, uint16_t size_px, bool bold) {
    rd_text_style_t st;
    st.flags         = bold ? (uint8_t)RD_STYLE_BOLD : (uint8_t)RD_STYLE_NORMAL;
    st.heading_level = 0u;
    st.size_px       = size_px;
    return font->resolve(font->ctx, &st);
}

static int32_t measure_cp_px(const rd_face_t *face, uint32_t cp) {
    if (face == NULL) {
        return 8;
    }
    int16_t adv = (face->measure_advance != NULL)
                ? face->measure_advance(face->ctx, cp)
                : face->em_width;
    return (adv > 0) ? (int32_t)adv : (int32_t)((face->size_px + 1u) / 2u);
}

static int32_t surf_measure_utf8(const rd_face_t *face, const char *str, size_t len) {
    if (face == NULL || str == NULL || len == 0u) {
        return 0;
    }
    int32_t total_w = 0;
    size_t pos = 0u;
    while (pos < len) {
        uint32_t cp = 0u;
        size_t n = app_utf8_decode(str + pos, len - pos, &cp);
        if (n == 0u) {
            break;
        }
        pos += n;
        if (cp < 0x20u || app_is_ignorable_cp(cp)) {
            continue;
        }
        total_w += measure_cp_px(face, cp);
    }
    return total_w;
}

static uint8_t sample_glyph_alpha(const rd_glyph_t *gl, int32_t gx, int32_t gy) {
    if (gx < 0 || gy < 0 || gx >= (int32_t)gl->width || gy >= (int32_t)gl->height) {
        return 0u;
    }
    const uint8_t *row = gl->bitmap + (size_t)gy * (size_t)gl->stride;
    if (gl->is_a8 != 0u) {
        return row[gx];
    }
    uint8_t bit = (uint8_t)((row[(uint32_t)gx >> 3] >> (7u - ((uint32_t)gx & 7u))) & 1u);
    return bit ? 255u : 0u;
}

static void surf_blit_glyph(argb_surface_t *s, int32_t pen_x, int32_t baseline_y,
                            const rd_glyph_t *gl, bool faux_bold, uint8_t fg_gray) {
    if (gl->bitmap == NULL || gl->width == 0u || gl->height == 0u) {
        return;
    }
    int32_t dst_x0 = pen_x + (int32_t)gl->bearing_x;
    int32_t dst_y0 = baseline_y - (int32_t)gl->bearing_y;
    int32_t out_w  = (int32_t)gl->width + (faux_bold ? 1 : 0);
    int32_t out_h  = (int32_t)gl->height;

    int32_t py_min = (dst_y0 < 0) ? 0 : dst_y0;
    int32_t py_max = (dst_y0 + out_h > (int32_t)s->height) ? (int32_t)s->height : (dst_y0 + out_h);
    int32_t px_min = (dst_x0 < 0) ? 0 : dst_x0;
    int32_t px_max = (dst_x0 + out_w > (int32_t)s->width) ? (int32_t)s->width : (dst_x0 + out_w);

    for (int32_t py = py_min; py < py_max; py++) {
        int32_t gy = py - dst_y0;
        uint32_t *drow = s->pixels + (size_t)py * (size_t)s->width;
        for (int32_t px = px_min; px < px_max; px++) {
            int32_t gx = px - dst_x0;
            uint8_t a = sample_glyph_alpha(gl, gx, gy);
            if (faux_bold) {
                uint8_t a_prev = sample_glyph_alpha(gl, gx - 1, gy);
                if (a_prev > a) {
                    a = a_prev;
                }
            }
            if (a == 0u) {
                continue;
            }
            uint32_t bg = drow[px] & 0xFFu;
            uint32_t out_g = (bg * (255u - (uint32_t)a) + (uint32_t)fg_gray * (uint32_t)a + 127u) / 255u;
            drow[px] = 0xFF000000u | (out_g << 16) | (out_g << 8) | out_g;
        }
    }
}

/* Draw single-line UTF-8 clipped to max_w (with "..." ellipsis on overflow) */
static int32_t surf_draw_utf8_clipped(argb_surface_t *s, const rd_face_t *face,
                                      int32_t x, int32_t baseline_y, int32_t max_w,
                                      const char *str, size_t len,
                                      bool bold, uint8_t fg_gray) {
    if (face == NULL || face->get_glyph == NULL || str == NULL || len == 0u || max_w <= 0) {
        return 0;
    }
    bool faux_bold = bold && ((face->real_styles & (uint8_t)RD_STYLE_BOLD) == 0u);
    int32_t total_w = surf_measure_utf8(face, str, len);
    bool need_ellipsis = (total_w > max_w);
    int32_t ell_w = need_ellipsis ? (measure_cp_px(face, (uint32_t)'.') * 3) : 0;
    int32_t budget = (need_ellipsis && max_w > ell_w) ? (max_w - ell_w) : max_w;

    int32_t cur_x = x;
    size_t pos = 0u;
    bool truncated = false;
    while (pos < len) {
        uint32_t cp = 0u;
        size_t n = app_utf8_decode(str + pos, len - pos, &cp);
        if (n == 0u) {
            break;
        }
        pos += n;
        if (cp < 0x20u || app_is_ignorable_cp(cp)) {
            continue;
        }
        int32_t adv = measure_cp_px(face, cp);
        if (cur_x - x + adv > budget) {
            truncated = true;
            break;
        }
        if (cp != 0x0020u && cp != 0x3000u) {
            rd_glyph_t gl;
            memset(&gl, 0, sizeof(gl));
            if (face->get_glyph(face->ctx, cp, &gl)) {
                surf_blit_glyph(s, cur_x, baseline_y, &gl, faux_bold, fg_gray);
            }
        }
        cur_x += adv;
    }

    if (truncated && need_ellipsis && max_w > ell_w) {
        int32_t dot_adv = measure_cp_px(face, (uint32_t)'.');
        for (int k = 0; k < 3; k++) {
            rd_glyph_t gl;
            memset(&gl, 0, sizeof(gl));
            if (face->get_glyph(face->ctx, (uint32_t)'.', &gl)) {
                surf_blit_glyph(s, cur_x, baseline_y, &gl, faux_bold, fg_gray);
            }
            cur_x += dot_adv;
        }
    }
    return cur_x - x;
}

/* -------------------------------------------------------------------------
 * Modal geometry & TOC active entry helper
 * ------------------------------------------------------------------------- */
static void compute_modal_geom(uint16_t vw, uint16_t vh, const rd_face_t *title_face,
                               const rd_face_t *body_face, modal_geom_t *out) {
    int32_t pad_x = (vw >= 360u) ? ((int32_t)vw / 12) : 10;
    int32_t pad_y = (vh >= 400u) ? ((int32_t)vh / 12) : 12;
    if (pad_x < 8) pad_x = 8;
    if (pad_y < 8) pad_y = 8;

    out->card_x = pad_x;
    out->card_y = pad_y;
    out->card_w = (int32_t)vw - pad_x * 2;
    out->card_h = (int32_t)vh - pad_y * 2;
    if (out->card_w < 60) out->card_w = (int32_t)vw;
    if (out->card_h < 80) out->card_h = (int32_t)vh;

    int32_t hdr_h = (int32_t)title_face->line_height + 16;
    int32_t ftr_h = (int32_t)body_face->line_height + 12;
    int32_t inner_pad = (vw >= 360u) ? 14 : 6;

    out->list_x = out->card_x + inner_pad;
    out->list_y = out->card_y + hdr_h + 6;
    out->list_w = out->card_w - inner_pad * 2 - 8;
    out->list_h = out->card_h - hdr_h - ftr_h - 12;
    if (out->list_w < 20) out->list_w = 20;
    if (out->list_h < (int32_t)body_face->line_height + 6) {
        out->list_h = (int32_t)body_face->line_height + 6;
    }

    out->row_h = (int32_t)body_face->line_height + ((vh >= 600u) ? 10 : 6);
    if (out->row_h < 12) out->row_h = 12;
    int32_t vrows = out->list_h / out->row_h;
    out->visible_rows = (vrows > 0) ? (uint32_t)vrows : 1u;
}

static uint32_t find_active_toc_entry(const app_toc_item_t *toc, uint32_t toc_count,
                                      uint32_t cur_ch, uint32_t page_end_off) {
    if (toc == NULL || toc_count == 0u) {
        return 0u;
    }
    uint32_t active = 0u;
    bool found = false;
    for (uint32_t i = 0u; i < toc_count; i++) {
        if (toc[i].chapter_index < cur_ch
            || (toc[i].chapter_index == cur_ch && toc[i].text_offset <= page_end_off)) {
            active = i;
            found  = true;
        }
    }
    if (!found) {
        for (uint32_t i = 0u; i < toc_count; i++) {
            if (toc[i].chapter_index >= cur_ch) {
                return i;
            }
        }
    }
    return active;
}

static void adjust_toc_scroll(uint32_t selected, uint32_t total, uint32_t vis_rows,
                              uint32_t *inout_scroll) {
    if (total == 0u || vis_rows == 0u) {
        *inout_scroll = 0u;
        return;
    }
    uint32_t sc = *inout_scroll;
    if (selected < sc) {
        sc = selected;
    } else if (selected >= sc + vis_rows) {
        sc = selected - vis_rows + 1u;
    }
    if (total > vis_rows && sc + vis_rows > total) {
        sc = total - vis_rows;
    } else if (total <= vis_rows) {
        sc = 0u;
    }
    *inout_scroll = sc;
}

/* -------------------------------------------------------------------------
 * Footnote line wrapper (honors U+2028 soft breaks & UTF-8 word/CJK wrap)
 * ------------------------------------------------------------------------- */
static void free_fn_lines(app_fn_line_t *lines, uint32_t count) {
    if (lines == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < count; i++) {
        free(lines[i].text);
    }
    free(lines);
}

static bool push_fn_line(app_fn_line_t **lines, uint32_t *count, uint32_t *cap,
                         const char *s, size_t len, int16_t indent_px, bool is_first) {
    if (*count >= *cap) {
        uint32_t ncap = (*cap == 0u) ? 16u : (*cap * 2u);
        app_fn_line_t *nl = (app_fn_line_t *)realloc(*lines, (size_t)ncap * sizeof(app_fn_line_t));
        if (nl == NULL) {
            return false;
        }
        *lines = nl;
        *cap   = ncap;
    }
    if (len > 65535u) {
        len = 65535u;
    }
    char *copy = (char *)malloc(len + 1u);
    if (copy == NULL) {
        return false;
    }
    if (len > 0u) {
        memcpy(copy, s, len);
    }
    copy[len] = '\0';

    app_fn_line_t *dst = &(*lines)[(*count)++];
    dst->text          = copy;
    dst->len           = (uint16_t)len;
    dst->indent_px     = indent_px;
    dst->is_first_line = is_first;
    return true;
}

static void build_wrapped_footnotes(const rd_session_t *session, const rd_face_t *body_face,
                                    int32_t max_w, app_fn_line_t **out_lines,
                                    uint32_t *out_line_count, uint16_t *out_fn_total) {
    *out_lines      = NULL;
    *out_line_count = 0u;
    uint16_t total  = rd_session_get_page_footnotes(session, NULL, 0u);
    *out_fn_total   = total;
    if (total == 0u || body_face == NULL || max_w <= 16) {
        return;
    }

    rd_page_footnote_t *notes = (rd_page_footnote_t *)calloc((size_t)total, sizeof(rd_page_footnote_t));
    if (notes == NULL) {
        return;
    }
    uint16_t got = rd_session_get_page_footnotes(session, notes, total);

    app_fn_line_t *lines = NULL;
    uint32_t count = 0u;
    uint32_t cap   = 0u;
    int16_t cont_indent = (int16_t)body_face->em_width;
    if ((int32_t)cont_indent > max_w / 4) {
        cont_indent = (int16_t)(max_w / 4);
    }

    for (uint16_t i = 0u; i < got; i++) {
        char prefix[32];
        int plen = snprintf(prefix, sizeof(prefix), "[#%u] ", (unsigned)(notes[i].footnote_index + 1u));
        if (plen < 0) plen = 0;

        size_t full_len = (size_t)plen + (size_t)notes[i].text_len;
        char *buf = (char *)malloc(full_len + 1u);
        if (buf == NULL) {
            break;
        }
        if (plen > 0) {
            memcpy(buf, prefix, (size_t)plen);
        }
        if (notes[i].text_len > 0u && notes[i].text != NULL) {
            memcpy(buf + plen, notes[i].text, (size_t)notes[i].text_len);
        }
        buf[full_len] = '\0';

        size_t line_start = 0u;
        size_t pos        = 0u;
        int32_t cur_w     = 0;
        bool first_line   = true;
        int16_t cur_ind   = 0;
        size_t last_space_end = 0u;
        size_t last_space_pos = 0u;
        bool have_space       = false;

        while (pos < full_len) {
            uint32_t cp = 0u;
            size_t n = app_utf8_decode(buf + pos, full_len - pos, &cp);
            if (n == 0u) {
                break;
            }

            /* Honor U+2028 soft line break inside footnote text */
            if (cp == 0x2028u) {
                (void)push_fn_line(&lines, &count, &cap,
                                   buf + line_start, pos - line_start,
                                   cur_ind, first_line);
                pos += n;
                line_start = pos;
                cur_w      = 0;
                first_line = false;
                cur_ind    = cont_indent;
                have_space = false;
                continue;
            }

            if (cp < 0x20u || app_is_ignorable_cp(cp)) {
                pos += n;
                continue;
            }

            int32_t avail = max_w - (int32_t)cur_ind;
            if (avail < 16) avail = 16;
            int32_t adv = measure_cp_px(body_face, cp);

            if (cur_w > 0 && cur_w + adv > avail) {
                if (have_space && last_space_pos > line_start) {
                    (void)push_fn_line(&lines, &count, &cap,
                                       buf + line_start, last_space_pos - line_start,
                                       cur_ind, first_line);
                    line_start = last_space_end;
                    pos        = line_start;
                } else {
                    (void)push_fn_line(&lines, &count, &cap,
                                       buf + line_start, pos - line_start,
                                       cur_ind, first_line);
                    line_start = pos;
                }
                cur_w      = 0;
                first_line = false;
                cur_ind    = cont_indent;
                have_space = false;
                continue;
            }

            if (cp == 0x0020u) {
                last_space_pos = pos;
                last_space_end = pos + n;
                have_space     = true;
            }
            cur_w += adv;
            pos   += n;
        }

        if (pos > line_start || first_line) {
            (void)push_fn_line(&lines, &count, &cap,
                               buf + line_start, pos - line_start,
                               cur_ind, first_line);
        }
        free(buf);
    }

    free(notes);
    *out_lines      = lines;
    *out_line_count = count;
}

/* -------------------------------------------------------------------------
 * UI Overlays: Debug Layout Boxes + Timing HUD ('G'), TOC ('T'), Footnotes ('N')
 * ------------------------------------------------------------------------- */
static void draw_debug_overlay(argb_surface_t *s, const rd_session_t *session,
                               const rd_font_t *font, const rd_page_info_t *info,
                               ikb_pixel_fmt_t cur_fmt, uint32_t container_open_us,
                               bool initial_chapter_untouched_open) {
    const rd_layout_cfg_t *cfg = &session->layout_cfg;

    /* 1. Content margin box border */
    int32_t mx = (int32_t)cfg->margin_left;
    int32_t my = (int32_t)cfg->margin_top;
    int32_t mw = (int32_t)cfg->viewport_w - (int32_t)cfg->margin_left - (int32_t)cfg->margin_right;
    int32_t mh = (int32_t)cfg->viewport_h - (int32_t)cfg->margin_top - (int32_t)cfg->margin_bottom;
    if (mw > 0 && mh > 0) {
        surf_stroke_dashed_rect(s, mx, my, mw, mh, 6u, 4u, 1, gray_to_argb(0x78u));
    }

    /* 2. Per-item bounding boxes on current page with distinct styles */
    const rd_layout_t *lay = rd_session_current_layout(session);
    if (lay != NULL && lay->items != NULL && lay->page_starts != NULL
        && session->cur_page < lay->page_count) {
        uint32_t i0 = lay->page_starts[session->cur_page];
        uint32_t i1 = lay->page_starts[session->cur_page + 1u];
        for (uint32_t idx = i0; idx < i1 && idx < lay->item_count; idx++) {
            const rd_item_t *it = &lay->items[idx];
            if (it->w <= 0 || it->h <= 0) {
                continue;
            }
            if (it->kind == (uint8_t)RD_ITEM_TEXT_LINE) {
                surf_stroke_dashed_rect(s, (int32_t)it->x, (int32_t)it->y,
                                        (int32_t)it->w, (int32_t)it->h,
                                        2u, 2u, 1, gray_to_argb(0x96u));
            } else if (it->kind == (uint8_t)RD_ITEM_BLOCK_IMAGE) {
                surf_stroke_dashed_rect(s, (int32_t)it->x, (int32_t)it->y,
                                        (int32_t)it->w, (int32_t)it->h,
                                        7u, 3u, 2, gray_to_argb(0x24u));
            } else if (it->kind == (uint8_t)RD_ITEM_HR) {
                surf_stroke_dashed_rect(s, (int32_t)it->x, (int32_t)it->y,
                                        (int32_t)it->w, (int32_t)it->h,
                                        4u, 2u, 1, gray_to_argb(0x50u));
            } else {
                surf_stroke_dashed_rect(s, (int32_t)it->x, (int32_t)it->y,
                                        (int32_t)it->w, (int32_t)it->h,
                                        1u, 3u, 1, gray_to_argb(0xB0u));
            }
        }
    }

    /* 3. Bottom status & microsecond timing HUD bar */
    uint16_t hud_px = (s->width >= 480u) ? 15u : 11u;
    const rd_face_t *hud_face = resolve_ui_face(font, hud_px, false);
    int32_t lh = (hud_face != NULL && hud_face->line_height > 0) ? (int32_t)hud_face->line_height : 14;
    int32_t asc = (hud_face != NULL && hud_face->ascent > 0) ? (int32_t)hud_face->ascent : 11;
    int32_t hud_h = lh * 2 + 12;
    int32_t hud_y = (int32_t)s->height - hud_h;
    if (hud_y < 0) {
        hud_y = 0;
        hud_h = (int32_t)s->height;
    }

    surf_fill_rect(s, 0, hud_y, (int32_t)s->width, hud_h, gray_to_argb(0x1Cu));
    surf_fill_rect(s, 0, hud_y, (int32_t)s->width, 2, gray_to_argb(0x00u));

    uint32_t disp_open_us = info->timings.open_us + (initial_chapter_untouched_open ? container_open_us : 0u);
    char line1[256];
    char line2[256];
    int n1 = snprintf(line1, sizeof(line1),
                      "Ch %" PRIu32 "/%" PRIu32 "  P %" PRIu32 "/%" PRIu32 "  %" PRIu32 ".%" PRIu32 "%%  "
                      "fmt:%s  %" PRIu16 "px  img:%s  ref:%s",
                      info->chapter_index + 1u, session->chapter_count,
                      info->page_index + 1u, info->page_count,
                      info->progress_permille / 10u, info->progress_permille % 10u,
                      fmt_label(cur_fmt),
                      cfg->base_size_px,
                      img_mode_label(cfg->image_mode),
                      info->refresh_hint == RD_REFRESH_GC16 ? "GC16" : "FAST");
    int n2 = snprintf(line2, sizeof(line2),
                      "timings: open=%" PRIu32 " read=%" PRIu32 " layout=%" PRIu32 " img=%" PRIu32 " raster=%" PRIu32 " us",
                      disp_open_us, info->timings.read_us, info->timings.layout_us,
                      info->timings.image_us, info->timings.raster_us);

    int32_t pad = (s->width >= 360u) ? 10 : 4;
    if (n1 > 0) {
        (void)surf_draw_utf8_clipped(s, hud_face, pad, hud_y + 5 + asc,
                                     (int32_t)s->width - pad * 2,
                                     line1, (size_t)n1, false, 0xFFu);
    }
    if (n2 > 0) {
        (void)surf_draw_utf8_clipped(s, hud_face, pad, hud_y + 7 + lh + asc,
                                     (int32_t)s->width - pad * 2,
                                     line2, (size_t)n2, false, 0xDCu);
    }
}

static void draw_modal_shell(argb_surface_t *s, const modal_geom_t *g,
                             const rd_face_t *title_face, const rd_face_t *body_face,
                             const char *title_str, const char *footer_str,
                             uint32_t scroll_top, uint32_t vis_rows, uint32_t total_rows) {
    surf_dim_backdrop(s);

    /* Crisp E-Ink modal card with drop shadow & 2px black border */
    surf_fill_rect(s, g->card_x + 4, g->card_y + 4, g->card_w, g->card_h, gray_to_argb(0x40u));
    surf_fill_rect(s, g->card_x, g->card_y, g->card_w, g->card_h, gray_to_argb(0xFFu));
    surf_stroke_rect(s, g->card_x, g->card_y, g->card_w, g->card_h, 2, gray_to_argb(0x00u));

    int32_t hdr_h = (int32_t)title_face->line_height + 16;
    surf_fill_rect(s, g->card_x + 2, g->card_y + 2, g->card_w - 4, hdr_h - 2, gray_to_argb(0xF0u));
    surf_fill_rect(s, g->card_x + 2, g->card_y + hdr_h, g->card_w - 4, 2, gray_to_argb(0x00u));

    (void)surf_draw_utf8_clipped(s, title_face,
                                 g->list_x, g->card_y + 8 + (int32_t)title_face->ascent,
                                 g->card_w - (g->list_x - g->card_x) * 2,
                                 title_str, strlen(title_str), true, 0x00u);

    int32_t ftr_y = g->card_y + g->card_h - ((int32_t)body_face->line_height + 12);
    surf_fill_rect(s, g->card_x + 2, ftr_y, g->card_w - 4, 1, gray_to_argb(0x88u));
    (void)surf_draw_utf8_clipped(s, body_face,
                                 g->list_x, ftr_y + 6 + (int32_t)body_face->ascent,
                                 g->card_w - (g->list_x - g->card_x) * 2,
                                 footer_str, strlen(footer_str), false, 0x44u);

    /* Scrollbar track & thumb when content overflows */
    if (total_rows > vis_rows && vis_rows > 0u) {
        int32_t sb_x = g->card_x + g->card_w - 8;
        int32_t sb_y = g->list_y;
        int32_t sb_h = g->list_h;
        surf_fill_rect(s, sb_x, sb_y, 4, sb_h, gray_to_argb(0xDFu));
        int32_t thumb_h = (int32_t)(((uint64_t)sb_h * (uint64_t)vis_rows) / (uint64_t)total_rows);
        if (thumb_h < 12) thumb_h = 12;
        if (thumb_h > sb_h) thumb_h = sb_h;
        uint32_t max_sc = total_rows - vis_rows;
        int32_t thumb_y = sb_y + (int32_t)(((uint64_t)(sb_h - thumb_h) * (uint64_t)scroll_top) / (uint64_t)max_sc);
        surf_fill_rect(s, sb_x, thumb_y, 4, thumb_h, gray_to_argb(0x22u));
    }
}

static void draw_toc_modal(argb_surface_t *s, const rd_font_t *font,
                           const app_toc_item_t *toc, uint32_t toc_count,
                           uint32_t toc_active, uint32_t toc_selected, uint32_t toc_scroll) {
    uint16_t title_px = (s->width >= 480u) ? 22u : 13u;
    uint16_t body_px  = (s->width >= 480u) ? 18u : 11u;
    const rd_face_t *title_face = resolve_ui_face(font, title_px, true);
    const rd_face_t *body_face  = resolve_ui_face(font, body_px, false);
    if (title_face == NULL || body_face == NULL) {
        return;
    }

    modal_geom_t g;
    compute_modal_geom(s->width, s->height, title_face, body_face, &g);

    char hdr_buf[128];
    if (toc_count > 0u) {
        (void)snprintf(hdr_buf, sizeof(hdr_buf),
                       "\xE7\x9B\xAE\xE5\xBD\x95 / TOC (%" PRIu32 " / %" PRIu32 ")",
                       toc_selected + 1u, toc_count);
    } else {
        (void)snprintf(hdr_buf, sizeof(hdr_buf), "\xE7\x9B\xAE\xE5\xBD\x95 / TOC");
    }

    draw_modal_shell(s, &g, title_face, body_face,
                     hdr_buf,
                     "[Up/Down] Select   [Enter/Click] Jump   [T/Esc] Close",
                     toc_scroll, g.visible_rows, toc_count);

    if (toc == NULL || toc_count == 0u) {
        const char *empty_msg = "\xE6\x97\xA0\xE7\x9B\xAE\xE5\xBD\x95 / No TOC";
        int32_t mw = surf_measure_utf8(title_face, empty_msg, strlen(empty_msg));
        int32_t tx = g.card_x + (g.card_w - mw) / 2;
        if (tx < g.list_x) tx = g.list_x;
        int32_t ty = g.list_y + g.list_h / 2 + (int32_t)title_face->ascent / 2;
        (void)surf_draw_utf8_clipped(s, title_face, tx, ty, g.list_w,
                                     empty_msg, strlen(empty_msg), false, 0x33u);
        return;
    }

    int32_t em = (body_face->em_width > 0) ? (int32_t)body_face->em_width : (int32_t)body_px;
    for (uint32_t r = 0u; r < g.visible_rows && (toc_scroll + r) < toc_count; r++) {
        uint32_t idx = toc_scroll + r;
        const app_toc_item_t *it = &toc[idx];
        int32_t ry = g.list_y + (int32_t)r * g.row_h;
        bool is_sel = (idx == toc_selected);
        bool is_act = (idx == toc_active);

        if (is_sel) {
            surf_fill_rect(s, g.list_x, ry, g.list_w, g.row_h - 1, gray_to_argb(0x18u));
        } else if (is_act) {
            surf_fill_rect(s, g.list_x, ry, g.list_w, g.row_h - 1, gray_to_argb(0xE6u));
            surf_stroke_rect(s, g.list_x, ry, g.list_w, g.row_h - 1, 1, gray_to_argb(0x66u));
        } else {
            surf_fill_rect(s, g.list_x, ry + g.row_h - 1, g.list_w, 1, gray_to_argb(0xE8u));
        }

        uint8_t fg = is_sel ? 0xFFu : 0x00u;
        /* Multi-level indentation: toc.level * 2 em (clamped to half width) */
        int32_t indent = (int32_t)it->level * 2 * em;
        if (indent > g.list_w / 2) {
            indent = g.list_w / 2;
        }
        int32_t text_x = g.list_x + 8 + indent;
        int32_t base_y = ry + (g.row_h - (int32_t)body_face->line_height) / 2 + (int32_t)body_face->ascent;

        if (is_act) {
            /* Active chapter marker bar on left of row */
            surf_fill_rect(s, g.list_x + 2, ry + 3, 3, g.row_h - 7, gray_to_argb(fg));
        }

        char ch_tag[24];
        int tag_len = snprintf(ch_tag, sizeof(ch_tag), "#%" PRIu32, it->chapter_index + 1u);
        int32_t tag_w = (tag_len > 0) ? surf_measure_utf8(body_face, ch_tag, (size_t)tag_len) : 0;
        int32_t right_pad = (tag_w > 0 && g.list_w > tag_w + 60) ? (tag_w + 14) : 6;
        int32_t avail_title_w = (g.list_x + g.list_w - right_pad) - text_x;
        if (avail_title_w > 8) {
            (void)surf_draw_utf8_clipped(s, body_face, text_x, base_y, avail_title_w,
                                         it->title, it->title_len, is_act || is_sel, fg);
        }
        if (tag_len > 0 && right_pad > 6) {
            uint8_t tag_fg = is_sel ? 0xD0u : 0x55u;
            (void)surf_draw_utf8_clipped(s, body_face,
                                         g.list_x + g.list_w - tag_w - 6, base_y,
                                         tag_w + 4, ch_tag, (size_t)tag_len, false, tag_fg);
        }
    }
}

static void draw_footnotes_modal(argb_surface_t *s, const rd_font_t *font,
                                 const app_fn_line_t *fn_lines, uint32_t fn_line_count,
                                 uint16_t fn_total, uint32_t fn_scroll) {
    uint16_t title_px = (s->width >= 480u) ? 22u : 13u;
    uint16_t body_px  = (s->width >= 480u) ? 18u : 11u;
    const rd_face_t *title_face = resolve_ui_face(font, title_px, true);
    const rd_face_t *body_face  = resolve_ui_face(font, body_px, false);
    if (title_face == NULL || body_face == NULL) {
        return;
    }

    modal_geom_t g;
    compute_modal_geom(s->width, s->height, title_face, body_face, &g);

    char hdr_buf[128];
    (void)snprintf(hdr_buf, sizeof(hdr_buf),
                   "\xE6\x9C\xAC\xE9\xA1\xB5\xE8\x84\x9A\xE6\xB3\xA8 / Footnotes (%" PRIu16 ")",
                   fn_total);

    draw_modal_shell(s, &g, title_face, body_face,
                     hdr_buf,
                     "[Up/Down/PgUp/PgDn] Scroll   [N/Esc] Close",
                     fn_scroll, g.visible_rows, fn_line_count);

    if (fn_total == 0u || fn_lines == NULL || fn_line_count == 0u) {
        /* "本页无脚注" */
        const char *empty_msg = "\xE6\x9C\xAC\xE9\xA1\xB5\xE6\x97\xA0\xE8\x84\x9A\xE6\xB3\xA8";
        int32_t mw = surf_measure_utf8(title_face, empty_msg, strlen(empty_msg));
        int32_t tx = g.card_x + (g.card_w - mw) / 2;
        if (tx < g.list_x) tx = g.list_x;
        int32_t ty = g.list_y + g.list_h / 2 + (int32_t)title_face->ascent / 2;
        (void)surf_draw_utf8_clipped(s, title_face, tx, ty, g.list_w,
                                     empty_msg, strlen(empty_msg), false, 0x33u);
        return;
    }

    for (uint32_t r = 0u; r < g.visible_rows && (fn_scroll + r) < fn_line_count; r++) {
        const app_fn_line_t *ln = &fn_lines[fn_scroll + r];
        int32_t ry = g.list_y + (int32_t)r * g.row_h;
        if (ln->is_first_line && (fn_scroll + r) > 0u) {
            surf_fill_rect(s, g.list_x, ry, g.list_w, 1, gray_to_argb(0xD0u));
        }
        int32_t tx = g.list_x + 4 + (int32_t)ln->indent_px;
        int32_t tw = g.list_w - 8 - (int32_t)ln->indent_px;
        int32_t base_y = ry + (g.row_h - (int32_t)body_face->line_height) / 2 + (int32_t)body_face->ascent;
        if (tw > 8 && ln->len > 0u) {
            (void)surf_draw_utf8_clipped(s, body_face, tx, base_y, tw,
                                         ln->text, ln->len, false, 0x00u);
        }
    }
}

/* -------------------------------------------------------------------------
 * Entry point (renamable to ikb_sdl_reader_main for headless CTest runner)
 * ------------------------------------------------------------------------- */
#ifdef IKB_SDL_TEST_ENTRY
int ikb_sdl_reader_main(int argc, char **argv);
int ikb_sdl_reader_main(int argc, char **argv)
#else
int main(int argc, char **argv)
#endif
{
    const char *input_path  = NULL;
    const char *font_path   = NULL;
    uint32_t size_px        = IKB_READER_DEFAULT_SIZE_PX;
    uint32_t width          = IKB_READER_DEFAULT_WIDTH;
    uint32_t height         = IKB_READER_DEFAULT_HEIGHT;
    double win_scale        = 1.0;
    uint32_t chapter_idx    = 0u;
    uint32_t page_idx       = 0u;
    ikb_pixel_fmt_t cur_fmt = IKB_PIX_I4;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(stdout);
            return 0;
        } else if (strcmp(arg, "--font") == 0 && i + 1 < argc) {
            font_path = argv[++i];
        } else if (strcmp(arg, "--size") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &size_px) || size_px < 8u || size_px > 256u) {
                fprintf(stderr, "error: invalid --size value (expected 8..256)\n");
                return 1;
            }
        } else if (strcmp(arg, "--width") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &width) || width < 64u || width > 8192u) {
                fprintf(stderr, "error: invalid --width value (expected 64..8192)\n");
                return 1;
            }
        } else if (strcmp(arg, "--height") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &height) || height < 64u || height > 8192u) {
                fprintf(stderr, "error: invalid --height value (expected 64..8192)\n");
                return 1;
            }
        } else if (strcmp(arg, "--scale") == 0 && i + 1 < argc) {
            if (!parse_scale_arg(argv[++i], &win_scale)) {
                fprintf(stderr, "error: invalid --scale value\n");
                return 1;
            }
        } else if (strcmp(arg, "--chapter") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &chapter_idx)) {
                fprintf(stderr, "error: invalid --chapter value\n");
                return 1;
            }
        } else if (strcmp(arg, "--page") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &page_idx)) {
                fprintf(stderr, "error: invalid --page value\n");
                return 1;
            }
        } else if (strcmp(arg, "--fmt") == 0 && i + 1 < argc) {
            const char *f = argv[++i];
            if (strcmp(f, "i4") == 0 || strcmp(f, "I4") == 0) {
                cur_fmt = IKB_PIX_I4;
            } else if (strcmp(f, "l8") == 0 || strcmp(f, "L8") == 0) {
                cur_fmt = IKB_PIX_L8;
            } else if (strcmp(f, "i1") == 0 || strcmp(f, "I1") == 0) {
                cur_fmt = IKB_PIX_I1;
            } else {
                fprintf(stderr, "error: invalid --fmt '%s' (expected l8|i4|i1)\n", f);
                return 1;
            }
        } else if (arg[0] != '-' && input_path == NULL) {
            input_path = arg;
        } else {
            fprintf(stderr, "error: unknown or incomplete argument '%s'\n", arg);
            print_usage(stderr);
            return 1;
        }
    }

    if (input_path == NULL) {
        print_usage(stderr);
        return 1;
    }

    int exit_code = 1;
    ikb_stdio_file_t st_file;
    memset(&st_file, 0, sizeof(st_file));
    ikb_io_t io;
    ikb_err_t err = ikb_stdio_open_read(&st_file, input_path, &io);
    if (err != IKB_OK) {
        fprintf(stderr, "error: failed to open '%s': %s\n", input_path, ikb_err_str(err));
        return 1;
    }

    uint8_t magic[4] = { 0 };
    err = io.read_at(io.ctx, 0ull, magic, 4u);
    if (err != IKB_OK) {
        fprintf(stderr, "error: failed to read header magic from '%s': %s\n",
                input_path, ikb_err_str(err));
        ikb_stdio_close(&st_file);
        return 1;
    }

    bool is_ikb = (memcmp(magic, "IKB1", 4u) == 0);
    bool is_ikc = (memcmp(magic, "IKC1", 4u) == 0);
    if (!is_ikb && !is_ikc) {
        fprintf(stderr, "error: '%s' is neither an IKB1 book nor an IKC1 chapter\n", input_path);
        ikb_stdio_close(&st_file);
        return 1;
    }

    ikb_reader_t book_reader;
    ikc_reader_t ch_reader;
    rd_ikb_source_t ikb_src;
    rd_ikc_source_t ikc_src;
    rd_source_t source;
    memset(&book_reader, 0, sizeof(book_reader));
    memset(&ch_reader, 0, sizeof(ch_reader));
    memset(&ikb_src, 0, sizeof(ikb_src));
    memset(&ikc_src, 0, sizeof(ikc_src));

    meta_load_ctx_t meta_ctx;
    toc_load_ctx_t toc_ctx;
    memset(&meta_ctx, 0, sizeof(meta_ctx));
    memset(&toc_ctx, 0, sizeof(toc_ctx));

    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    uint64_t t_open0 = monotonic_clock_us(NULL);

    if (is_ikb) {
        err = ikb_open(&book_reader, &io, NULL);
        if (err == IKB_OK) {
            err = rd_source_from_ikb(&ikb_src, &book_reader, alloc, &source);
        }
        if (err == IKB_OK && book_reader.hdr.meta_size > 0u) {
            (void)ikb_read_meta(&book_reader, alloc, on_book_meta_cb, &meta_ctx);
        }
        if (err == IKB_OK && book_reader.hdr.toc_count > 0u) {
            ikb_err_t terr = ikb_read_toc(&book_reader, alloc, on_book_toc_cb, &toc_ctx);
            if (terr != IKB_OK || toc_ctx.oom) {
                free_toc_items(toc_ctx.items, toc_ctx.count);
                memset(&toc_ctx, 0, sizeof(toc_ctx));
            }
        }
    } else {
        err = ikc_open(&ch_reader, &io, NULL);
        if (err == IKB_OK) {
            err = rd_source_from_ikc(&ikc_src, &ch_reader, &source);
        }
    }

    uint64_t t_open1 = monotonic_clock_us(NULL);
    uint32_t container_open_us = (t_open1 >= t_open0) ? (uint32_t)(t_open1 - t_open0) : 0u;

    if (err != IKB_OK) {
        fprintf(stderr, "error: failed to open InkBook container '%s': %s\n",
                input_path, ikb_err_str(err));
        free(meta_ctx.title);
        free_toc_items(toc_ctx.items, toc_ctx.count);
        ikb_stdio_close(&st_file);
        return 1;
    }

    rd_builtin_font_t builtin_font;
    rd_ttf_font_t ttf_font;
    memset(&ttf_font, 0, sizeof(ttf_font));
    bool using_ttf = false;
    rd_font_t font;

    if (font_path != NULL) {
        ikb_err_t ferr = rd_ttf_font_open_file(&ttf_font, font_path, &font);
        if (ferr == IKB_OK) {
            using_ttf = true;
        } else {
            fprintf(stderr, "warning: failed to load TTF font '%s' (%s); falling back to builtin font\n",
                    font_path, ikb_err_str(ferr));
            rd_builtin_font_init(&builtin_font, &font);
        }
    } else {
        rd_builtin_font_init(&builtin_font, &font);
    }

    rd_image_decoder_t img_dec;
    rd_stb_image_decoder_init(&img_dec);

    rd_session_cfg_t scfg;
    rd_session_cfg_default(&scfg);
    scfg.source                   = &source;
    scfg.font                     = &font;
    scfg.image_decoder            = &img_dec;
    scfg.alloc                    = alloc;
    scfg.scratch_alloc            = alloc;
    scfg.clock_fn                 = monotonic_clock_us;
    scfg.keep_adjacent_layouts    = true;
    scfg.layout_cfg.viewport_w    = (uint16_t)width;
    scfg.layout_cfg.viewport_h    = (uint16_t)height;
    scfg.layout_cfg.base_size_px  = (uint16_t)size_px;
    if (width < 120u) {
        scfg.layout_cfg.margin_left  = 8u;
        scfg.layout_cfg.margin_right = 8u;
    }
    if (height < 120u) {
        scfg.layout_cfg.margin_top    = 8u;
        scfg.layout_cfg.margin_bottom = 8u;
    }

    rd_session_t session;
    memset(&session, 0, sizeof(session));
    err = rd_session_open(&session, &scfg, NULL);
    if (err != IKB_OK) {
        fprintf(stderr, "error: rd_session_open failed: %s\n", ikb_err_str(err));
        goto cleanup_font;
    }

    bool initial_open_timings = true;
    if (chapter_idx != 0u) {
        err = rd_session_goto_chapter(&session, chapter_idx, 0u);
        if (err != IKB_OK) {
            fprintf(stderr, "error: failed to open chapter %" PRIu32 ": %s\n",
                    chapter_idx, ikb_err_str(err));
            goto cleanup_session;
        }
        initial_open_timings = false;
    }
    if (page_idx != 0u) {
        err = rd_session_goto_page(&session, page_idx);
        if (err != IKB_OK) {
            fprintf(stderr, "error: page %" PRIu32 " out of range\n", page_idx);
            goto cleanup_session;
        }
        initial_open_timings = false;
    }

    size_t pix_count = (size_t)width * (size_t)height;
    uint8_t  *fb_buf   = (uint8_t *)malloc(pix_count);
    uint8_t  *l8_buf   = (uint8_t *)malloc(pix_count);
    uint32_t *argb_buf = (uint32_t *)malloc(pix_count * sizeof(uint32_t));
    if (fb_buf == NULL || l8_buf == NULL || argb_buf == NULL) {
        fprintf(stderr, "error: out of memory allocating display buffers\n");
        free(fb_buf);
        free(l8_buf);
        free(argb_buf);
        goto cleanup_session;
    }

    int win_w = (int)((double)width * win_scale + 0.5);
    int win_h = (int)((double)height * win_scale + 0.5);
    if (win_w < 1) win_w = 1;
    if (win_h < 1) win_h = 1;

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "error: SDL_Init failed: %s\n", SDL_GetError());
        free(fb_buf);
        free(l8_buf);
        free(argb_buf);
        goto cleanup_session;
    }

    (void)SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");

    const char *display_title = (meta_ctx.title != NULL && meta_ctx.title[0] != '\0')
                              ? meta_ctx.title
                              : path_basename(input_path);

    SDL_Window *window = SDL_CreateWindow(
        display_title,
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        win_w,
        win_h,
        SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI
    );
    if (window == NULL) {
        fprintf(stderr, "error: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        free(fb_buf);
        free(l8_buf);
        free(argb_buf);
        goto cleanup_session;
    }

    SDL_Renderer *renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC
    );
    if (renderer == NULL) {
        renderer = SDL_CreateRenderer(window, -1, 0u);
    }
    if (renderer == NULL) {
        fprintf(stderr, "error: SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        free(fb_buf);
        free(l8_buf);
        free(argb_buf);
        goto cleanup_session;
    }

    SDL_Texture *texture = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
        (int)width, (int)height
    );
    if (texture == NULL) {
        fprintf(stderr, "error: SDL_CreateTexture failed: %s\n", SDL_GetError());
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        free(fb_buf);
        free(l8_buf);
        free(argb_buf);
        goto cleanup_session;
    }

    app_modal_t modal      = APP_MODAL_NONE;
    bool debug_hud         = false;
    bool page_dirty        = true;
    bool needs_present     = true;
    bool running           = true;

    uint32_t toc_active    = 0u;
    uint32_t toc_selected  = 0u;
    uint32_t toc_scroll    = 0u;

    app_fn_line_t *fn_lines   = NULL;
    uint32_t fn_line_count    = 0u;
    uint16_t fn_total         = 0u;
    uint32_t fn_scroll        = 0u;

    while (running) {
        if (needs_present) {
            if (page_dirty) {
                uint16_t fb_stride = 0u;
                (void)ikb_pixel_calc_stride(cur_fmt, (uint16_t)width, &fb_stride);
                rd_fb_t fb;
                fb.pixels = fb_buf;
                fb.width  = (uint16_t)width;
                fb.height = (uint16_t)height;
                fb.stride = fb_stride;
                fb.fmt    = cur_fmt;

                err = rd_session_raster_page(&session, &fb);
                if (err != IKB_OK) {
                    fprintf(stderr, "error: rd_session_raster_page failed: %s\n", ikb_err_str(err));
                    break;
                }
                err = ikb_pixel_convert(fb.pixels, fb.stride, fb.fmt,
                                        l8_buf, (uint16_t)width, IKB_PIX_L8,
                                        (uint16_t)width, (uint16_t)height,
                                        IKB_DITHER_NONE, NULL);
                if (err != IKB_OK) {
                    fprintf(stderr, "error: ikb_pixel_convert failed: %s\n", ikb_err_str(err));
                    break;
                }
                page_dirty = false;
            }

            /* Expand L8 surface into ARGB8888 display buffer */
            for (size_t k = 0u; k < pix_count; k++) {
                uint32_t g = l8_buf[k];
                argb_buf[k] = 0xFF000000u | (g << 16) | (g << 8) | g;
            }

            rd_page_info_t info;
            (void)rd_session_get_page_info(&session, &info);

            argb_surface_t surf;
            surf.pixels = argb_buf;
            surf.width  = (uint16_t)width;
            surf.height = (uint16_t)height;

            if (debug_hud) {
                draw_debug_overlay(&surf, &session, &font, &info, cur_fmt,
                                   container_open_us, initial_open_timings);
            }
            if (modal == APP_MODAL_TOC) {
                draw_toc_modal(&surf, &font, toc_ctx.items, toc_ctx.count,
                               toc_active, toc_selected, toc_scroll);
            } else if (modal == APP_MODAL_FOOTNOTES) {
                draw_footnotes_modal(&surf, &font, fn_lines, fn_line_count,
                                     fn_total, fn_scroll);
            }

            char win_title[512];
            (void)snprintf(win_title, sizeof(win_title),
                           "%s — Ch %" PRIu32 "/%" PRIu32 " P %" PRIu32 "/%" PRIu32
                           " (%" PRIu32 ".%" PRIu32 "%%) | %s | %" PRIu16 "px | img:%s",
                           display_title,
                           info.chapter_index + 1u, session.chapter_count,
                           info.page_index + 1u, info.page_count,
                           info.progress_permille / 10u, info.progress_permille % 10u,
                           fmt_label(cur_fmt),
                           session.layout_cfg.base_size_px,
                           img_mode_label(session.layout_cfg.image_mode));
            SDL_SetWindowTitle(window, win_title);

            (void)SDL_UpdateTexture(texture, NULL, argb_buf, (int)((size_t)width * sizeof(uint32_t)));
            (void)SDL_RenderClear(renderer);
            (void)SDL_RenderCopy(renderer, texture, NULL, NULL);
            SDL_RenderPresent(renderer);
            needs_present = false;
        }

        SDL_Event ev;
        if (SDL_WaitEvent(&ev) == 0) {
            break;
        }

        /* Compute modal geometry once per event when a modal is active */
        uint16_t ui_title_px = (width >= 480u) ? 22u : 13u;
        uint16_t ui_body_px  = (width >= 480u) ? 18u : 11u;
        const rd_face_t *ui_title_face = resolve_ui_face(&font, ui_title_px, true);
        const rd_face_t *ui_body_face  = resolve_ui_face(&font, ui_body_px, false);
        modal_geom_t mgeom;
        memset(&mgeom, 0, sizeof(mgeom));
        if (ui_title_face != NULL && ui_body_face != NULL) {
            compute_modal_geom((uint16_t)width, (uint16_t)height, ui_title_face, ui_body_face, &mgeom);
        }

        if (ev.type == SDL_QUIT) {
            running = false;
        } else if (ev.type == SDL_WINDOWEVENT) {
            if (ev.window.event == SDL_WINDOWEVENT_EXPOSED
                || ev.window.event == SDL_WINDOWEVENT_RESIZED
                || ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                needs_present = true;
            }
        } else if (ev.type == SDL_KEYDOWN) {
            SDL_Keycode sym = ev.key.keysym.sym;

            if (sym == SDLK_q) {
                running = false;
            } else if (sym == SDLK_ESCAPE) {
                if (modal != APP_MODAL_NONE) {
                    modal         = APP_MODAL_NONE;
                    needs_present = true;
                } else {
                    running = false;
                }
            } else if (sym == SDLK_t) {
                if (modal == APP_MODAL_TOC) {
                    modal = APP_MODAL_NONE;
                } else {
                    rd_page_info_t pinfo;
                    (void)rd_session_get_page_info(&session, &pinfo);
                    toc_active   = find_active_toc_entry(toc_ctx.items, toc_ctx.count,
                                                         pinfo.chapter_index, pinfo.text_end_offset);
                    toc_selected = toc_active;
                    adjust_toc_scroll(toc_selected, toc_ctx.count, mgeom.visible_rows, &toc_scroll);
                    modal = APP_MODAL_TOC;
                }
                needs_present = true;
            } else if (sym == SDLK_n) {
                if (modal == APP_MODAL_FOOTNOTES) {
                    modal = APP_MODAL_NONE;
                } else {
                    free_fn_lines(fn_lines, fn_line_count);
                    fn_lines      = NULL;
                    fn_line_count = 0u;
                    fn_total      = 0u;
                    fn_scroll     = 0u;
                    build_wrapped_footnotes(&session, ui_body_face, mgeom.list_w - 8,
                                            &fn_lines, &fn_line_count, &fn_total);
                    modal = APP_MODAL_FOOTNOTES;
                }
                needs_present = true;
            } else if (sym == SDLK_g) {
                debug_hud     = !debug_hud;
                needs_present = true;
            } else if (sym == SDLK_b) {
                /* Cycle L8 -> I4 -> I1 -> L8 */
                if (cur_fmt == IKB_PIX_L8) {
                    cur_fmt = IKB_PIX_I4;
                } else if (cur_fmt == IKB_PIX_I4) {
                    cur_fmt = IKB_PIX_I1;
                } else {
                    cur_fmt = IKB_PIX_L8;
                }
                page_dirty    = true;
                needs_present = true;
            } else if (modal == APP_MODAL_TOC) {
                if (sym == SDLK_UP) {
                    if (toc_selected > 0u) {
                        toc_selected--;
                        adjust_toc_scroll(toc_selected, toc_ctx.count, mgeom.visible_rows, &toc_scroll);
                        needs_present = true;
                    }
                } else if (sym == SDLK_DOWN) {
                    if (toc_selected + 1u < toc_ctx.count) {
                        toc_selected++;
                        adjust_toc_scroll(toc_selected, toc_ctx.count, mgeom.visible_rows, &toc_scroll);
                        needs_present = true;
                    }
                } else if (sym == SDLK_PAGEUP) {
                    if (toc_ctx.count > 0u) {
                        uint32_t step = (mgeom.visible_rows > 0u) ? mgeom.visible_rows : 1u;
                        toc_selected = (toc_selected > step) ? (toc_selected - step) : 0u;
                        adjust_toc_scroll(toc_selected, toc_ctx.count, mgeom.visible_rows, &toc_scroll);
                        needs_present = true;
                    }
                } else if (sym == SDLK_PAGEDOWN) {
                    if (toc_ctx.count > 0u) {
                        uint32_t step = (mgeom.visible_rows > 0u) ? mgeom.visible_rows : 1u;
                        toc_selected = (toc_selected + step < toc_ctx.count)
                                     ? (toc_selected + step)
                                     : (toc_ctx.count - 1u);
                        adjust_toc_scroll(toc_selected, toc_ctx.count, mgeom.visible_rows, &toc_scroll);
                        needs_present = true;
                    }
                } else if (sym == SDLK_HOME) {
                    if (toc_ctx.count > 0u) {
                        toc_selected  = 0u;
                        toc_scroll    = 0u;
                        needs_present = true;
                    }
                } else if (sym == SDLK_END) {
                    if (toc_ctx.count > 0u) {
                        toc_selected = toc_ctx.count - 1u;
                        adjust_toc_scroll(toc_selected, toc_ctx.count, mgeom.visible_rows, &toc_scroll);
                        needs_present = true;
                    }
                } else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) {
                    if (toc_ctx.count > 0u && toc_selected < toc_ctx.count) {
                        const app_toc_item_t *target = &toc_ctx.items[toc_selected];
                        if (rd_session_goto_chapter(&session, target->chapter_index, target->text_offset) == IKB_OK) {
                            initial_open_timings = false;
                            page_dirty           = true;
                        }
                    }
                    modal         = APP_MODAL_NONE;
                    needs_present = true;
                }
            } else if (modal == APP_MODAL_FOOTNOTES) {
                uint32_t max_sc = (fn_line_count > mgeom.visible_rows)
                                ? (fn_line_count - mgeom.visible_rows)
                                : 0u;
                if (sym == SDLK_UP) {
                    if (fn_scroll > 0u) {
                        fn_scroll--;
                        needs_present = true;
                    }
                } else if (sym == SDLK_DOWN) {
                    if (fn_scroll < max_sc) {
                        fn_scroll++;
                        needs_present = true;
                    }
                } else if (sym == SDLK_PAGEUP) {
                    uint32_t step = (mgeom.visible_rows > 0u) ? mgeom.visible_rows : 1u;
                    fn_scroll     = (fn_scroll > step) ? (fn_scroll - step) : 0u;
                    needs_present = true;
                } else if (sym == SDLK_PAGEDOWN) {
                    uint32_t step = (mgeom.visible_rows > 0u) ? mgeom.visible_rows : 1u;
                    fn_scroll     = (fn_scroll + step <= max_sc) ? (fn_scroll + step) : max_sc;
                    needs_present = true;
                }
            } else {
                /* Normal reading mode (no modal active) */
                if (sym == SDLK_RIGHT || sym == SDLK_PAGEDOWN || sym == SDLK_SPACE) {
                    if (rd_session_next_page(&session) == IKB_OK) {
                        initial_open_timings = false;
                        page_dirty           = true;
                        needs_present        = true;
                    }
                } else if (sym == SDLK_LEFT || sym == SDLK_PAGEUP) {
                    if (rd_session_prev_page(&session) == IKB_OK) {
                        initial_open_timings = false;
                        page_dirty           = true;
                        needs_present        = true;
                    }
                } else if (sym == SDLK_PLUS || sym == SDLK_EQUALS || sym == SDLK_KP_PLUS) {
                    uint16_t cur_sz = session.layout_cfg.base_size_px;
                    uint16_t next_sz = (cur_sz + IKB_READER_ZOOM_STEP_PX <= IKB_READER_MAX_ZOOM_PX)
                                     ? (uint16_t)(cur_sz + IKB_READER_ZOOM_STEP_PX)
                                     : (uint16_t)IKB_READER_MAX_ZOOM_PX;
                    if (next_sz < IKB_READER_MIN_ZOOM_PX) {
                        next_sz = (uint16_t)IKB_READER_MIN_ZOOM_PX;
                    }
                    if (next_sz != cur_sz && rd_session_set_font_size(&session, next_sz) == IKB_OK) {
                        initial_open_timings = false;
                        page_dirty           = true;
                        needs_present        = true;
                    }
                } else if (sym == SDLK_MINUS || sym == SDLK_KP_MINUS) {
                    uint16_t cur_sz = session.layout_cfg.base_size_px;
                    uint16_t next_sz = (cur_sz > IKB_READER_MIN_ZOOM_PX + IKB_READER_ZOOM_STEP_PX)
                                     ? (uint16_t)(cur_sz - IKB_READER_ZOOM_STEP_PX)
                                     : (uint16_t)IKB_READER_MIN_ZOOM_PX;
                    if (next_sz > IKB_READER_MAX_ZOOM_PX) {
                        next_sz = (uint16_t)IKB_READER_MAX_ZOOM_PX;
                    }
                    if (next_sz != cur_sz && rd_session_set_font_size(&session, next_sz) == IKB_OK) {
                        initial_open_timings = false;
                        page_dirty           = true;
                        needs_present        = true;
                    }
                } else if (sym == SDLK_i) {
                    uint8_t next_mode = (uint8_t)((session.layout_cfg.image_mode + 1u) & 3u);
                    if (rd_session_set_image_mode(&session, next_mode) == IKB_OK) {
                        initial_open_timings = false;
                        page_dirty           = true;
                        needs_present        = true;
                    }
                }
            }
        } else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
            int cur_w = win_w;
            int cur_h = win_h;
            SDL_GetWindowSize(window, &cur_w, &cur_h);
            if (cur_w <= 0) cur_w = win_w;
            if (cur_h <= 0) cur_h = win_h;

            int32_t vx = (int32_t)(((int64_t)ev.button.x * (int64_t)width) / (int64_t)cur_w);
            int32_t vy = (int32_t)(((int64_t)ev.button.y * (int64_t)height) / (int64_t)cur_h);

            if (modal == APP_MODAL_TOC) {
                bool inside_card = (vx >= mgeom.card_x && vx < mgeom.card_x + mgeom.card_w
                                 && vy >= mgeom.card_y && vy < mgeom.card_y + mgeom.card_h);
                if (!inside_card) {
                    modal         = APP_MODAL_NONE;
                    needs_present = true;
                } else if (toc_ctx.count > 0u && mgeom.row_h > 0
                           && vx >= mgeom.list_x && vx < mgeom.list_x + mgeom.list_w
                           && vy >= mgeom.list_y && vy < mgeom.list_y + mgeom.list_h) {
                    uint32_t row = (uint32_t)((vy - mgeom.list_y) / mgeom.row_h);
                    uint32_t clicked_idx = toc_scroll + row;
                    if (row < mgeom.visible_rows && clicked_idx < toc_ctx.count) {
                        toc_selected = clicked_idx;
                        const app_toc_item_t *target = &toc_ctx.items[toc_selected];
                        if (rd_session_goto_chapter(&session, target->chapter_index, target->text_offset) == IKB_OK) {
                            initial_open_timings = false;
                            page_dirty           = true;
                        }
                        modal         = APP_MODAL_NONE;
                        needs_present = true;
                    }
                }
            } else if (modal == APP_MODAL_FOOTNOTES) {
                bool inside_card = (vx >= mgeom.card_x && vx < mgeom.card_x + mgeom.card_w
                                 && vy >= mgeom.card_y && vy < mgeom.card_y + mgeom.card_h);
                if (!inside_card) {
                    modal         = APP_MODAL_NONE;
                    needs_present = true;
                }
            } else {
                if (vx < (int32_t)width / 3) {
                    if (rd_session_prev_page(&session) == IKB_OK) {
                        initial_open_timings = false;
                        page_dirty           = true;
                        needs_present        = true;
                    }
                } else if (vx >= ((int32_t)width * 2) / 3) {
                    if (rd_session_next_page(&session) == IKB_OK) {
                        initial_open_timings = false;
                        page_dirty           = true;
                        needs_present        = true;
                    }
                }
            }
        } else if (ev.type == SDL_MOUSEWHEEL) {
            if (modal == APP_MODAL_TOC) {
                if (toc_ctx.count > mgeom.visible_rows) {
                    uint32_t max_sc = toc_ctx.count - mgeom.visible_rows;
                    if (ev.wheel.y > 0 && toc_scroll > 0u) {
                        toc_scroll--;
                        needs_present = true;
                    } else if (ev.wheel.y < 0 && toc_scroll < max_sc) {
                        toc_scroll++;
                        needs_present = true;
                    }
                }
            } else if (modal == APP_MODAL_FOOTNOTES) {
                if (fn_line_count > mgeom.visible_rows) {
                    uint32_t max_sc = fn_line_count - mgeom.visible_rows;
                    if (ev.wheel.y > 0 && fn_scroll > 0u) {
                        fn_scroll--;
                        needs_present = true;
                    } else if (ev.wheel.y < 0 && fn_scroll < max_sc) {
                        fn_scroll++;
                        needs_present = true;
                    }
                }
            } else {
                if (ev.wheel.y < 0) {
                    if (rd_session_next_page(&session) == IKB_OK) {
                        initial_open_timings = false;
                        page_dirty           = true;
                        needs_present        = true;
                    }
                } else if (ev.wheel.y > 0) {
                    if (rd_session_prev_page(&session) == IKB_OK) {
                        initial_open_timings = false;
                        page_dirty           = true;
                        needs_present        = true;
                    }
                }
            }
        }
    }

    exit_code = 0;

    free_fn_lines(fn_lines, fn_line_count);
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    free(fb_buf);
    free(l8_buf);
    free(argb_buf);

cleanup_session:
    rd_session_close(&session);
cleanup_font:
    if (using_ttf) {
        rd_ttf_font_close(&ttf_font);
    }
    free(meta_ctx.title);
    free_toc_items(toc_ctx.items, toc_ctx.count);
    if (is_ikb) {
        rd_source_ikb_free(&ikb_src);
    }
    ikb_stdio_close(&st_file);
    return exit_code;
}
