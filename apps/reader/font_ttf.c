#include "font_ttf.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

static uint32_t hash_size_cp(uint16_t size_px, uint32_t cp) {
    uint32_t h = ((uint32_t)size_px << 20) ^ (cp * 2654435761u);
    return h ^ (h >> 13);
}

static int16_t ttf_face_measure(void *ctx, uint32_t codepoint) {
    rd_ttf_face_slot_t *slot = (rd_ttf_face_slot_t *)ctx;
    rd_ttf_font_t *tf = slot->owner;
    const stbtt_fontinfo *info = (const stbtt_fontinfo *)tf->stb_info;

    uint32_t idx = hash_size_cp(slot->size_px, codepoint) & (RD_TTF_ADV_CACHE_SIZE - 1u);
    rd_ttf_adv_entry_t *e = &tf->adv_cache[idx];
    if (e->valid && e->size_px == slot->size_px && e->codepoint == codepoint) {
        return e->advance;
    }

    int glyph_idx = stbtt_FindGlyphIndex(info, (int)codepoint);
    int16_t adv_px = 0;
    if (glyph_idx == 0 && codepoint != 0x0020u && codepoint != 0x3000u) {
        adv_px = rd_builtin_measure_at_size(codepoint, slot->size_px);
    } else {
        int raw_adv = 0;
        int raw_lsb = 0;
        stbtt_GetGlyphHMetrics(info, glyph_idx, &raw_adv, &raw_lsb);
        adv_px = (int16_t)floorf((float)raw_adv * slot->scale + 0.5f);
        if (adv_px <= 0) {
            adv_px = rd_builtin_measure_at_size(codepoint, slot->size_px);
        }
    }

    e->valid     = true;
    e->size_px   = slot->size_px;
    e->codepoint = codepoint;
    e->advance   = adv_px;
    return adv_px;
}

static bool ttf_face_prewarm(void *ctx, const char *utf8, size_t len) {
    if (ctx == NULL || utf8 == NULL) {
        return false;
    }
    const uint8_t *s = (const uint8_t *)utf8;
    size_t pos = 0u;
    while (pos < len) {
        uint8_t b0 = s[pos];
        uint32_t cp = 0u;
        size_t adv = 1u;
        if (b0 < 0x80u) {
            cp = b0;
        } else if (b0 >= 0xC2u && b0 < 0xE0u && pos + 2u <= len) {
            cp = (((uint32_t)(b0 & 0x1Fu)) << 6) | (uint32_t)(s[pos + 1u] & 0x3Fu);
            adv = 2u;
        } else if (b0 >= 0xE0u && b0 < 0xF0u && pos + 3u <= len) {
            cp = (((uint32_t)(b0 & 0x0Fu)) << 12)
               | (((uint32_t)(s[pos + 1u] & 0x3Fu)) << 6)
               | (uint32_t)(s[pos + 2u] & 0x3Fu);
            adv = 3u;
        } else if (b0 >= 0xF0u && b0 <= 0xF4u && pos + 4u <= len) {
            cp = (((uint32_t)(b0 & 0x07u)) << 18)
               | (((uint32_t)(s[pos + 1u] & 0x3Fu)) << 12)
               | (((uint32_t)(s[pos + 2u] & 0x3Fu)) << 6)
               | (uint32_t)(s[pos + 3u] & 0x3Fu);
            adv = 4u;
        }
        if (cp >= 0x20u) {
            (void)ttf_face_measure(ctx, cp);
        }
        pos += adv;
    }
    return true;
}

static bool ttf_face_get_glyph(void *ctx, uint32_t codepoint, rd_glyph_t *out) {
    rd_ttf_face_slot_t *slot = (rd_ttf_face_slot_t *)ctx;
    rd_ttf_font_t *tf = slot->owner;
    const stbtt_fontinfo *info = (const stbtt_fontinfo *)tf->stb_info;

    if (out == NULL) {
        return false;
    }

    /* Check LRU glyph cache */
    for (uint32_t i = 0u; i < RD_TTF_GLYPH_CACHE_CAP; i++) {
        rd_ttf_glyph_entry_t *ge = &tf->glyph_cache[i];
        if (ge->valid && ge->size_px == slot->size_px && ge->codepoint == codepoint) {
            ge->lru_tick   = ++tf->lru_tick;
            out->bitmap    = ge->bitmap;
            out->width     = ge->width;
            out->height    = ge->height;
            out->stride    = ge->stride;
            out->bearing_x = ge->bearing_x;
            out->bearing_y = ge->bearing_y;
            out->advance   = ge->advance;
            out->is_a8     = ge->is_a8;
            return true;
        }
    }

    int glyph_idx = stbtt_FindGlyphIndex(info, (int)codepoint);
    if (glyph_idx == 0 && codepoint != 0x0020u && codepoint != 0x3000u) {
        return rd_builtin_render_glyph_at_size(codepoint, slot->size_px,
                                               tf->fallback_bmp, sizeof(tf->fallback_bmp),
                                               out);
    }

    int16_t adv_px = ttf_face_measure(ctx, codepoint);
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetGlyphBitmapBox(info, glyph_idx, slot->scale, slot->scale, &x0, &y0, &x1, &y1);
    int gw = x1 - x0;
    int gh = y1 - y0;

    uint8_t *bmp = NULL;
    if (gw > 0 && gh > 0) {
        size_t bsz = (size_t)gw * (size_t)gh;
        bmp = (uint8_t *)calloc(1u, bsz);
        if (bmp == NULL) {
            return false;
        }
        stbtt_MakeGlyphBitmap(info, bmp, gw, gh, gw, slot->scale, slot->scale, glyph_idx);
    } else {
        gw = 0;
        gh = 0;
    }

    uint32_t victim = 0u;
    for (uint32_t i = 0u; i < RD_TTF_GLYPH_CACHE_CAP; i++) {
        if (!tf->glyph_cache[i].valid) {
            victim = i;
            break;
        }
        if (tf->glyph_cache[i].lru_tick < tf->glyph_cache[victim].lru_tick) {
            victim = i;
        }
    }

    rd_ttf_glyph_entry_t *ge = &tf->glyph_cache[victim];
    free(ge->bitmap);
    ge->valid     = true;
    ge->size_px   = slot->size_px;
    ge->codepoint = codepoint;
    ge->lru_tick  = ++tf->lru_tick;
    ge->width     = (uint16_t)gw;
    ge->height    = (uint16_t)gh;
    ge->stride    = (uint16_t)gw;
    ge->bearing_x = (int16_t)x0;
    ge->bearing_y = (int16_t)(-y0);
    ge->advance   = adv_px;
    ge->is_a8     = 1u;
    ge->bitmap    = bmp;

    out->bitmap    = ge->bitmap;
    out->width     = ge->width;
    out->height    = ge->height;
    out->stride    = ge->stride;
    out->bearing_x = ge->bearing_x;
    out->bearing_y = ge->bearing_y;
    out->advance   = ge->advance;
    out->is_a8     = 1u;
    return true;
}

static const rd_face_t *ttf_font_resolve(void *ctx, const rd_text_style_t *style) {
    rd_ttf_font_t *tf = (rd_ttf_font_t *)ctx;
    const stbtt_fontinfo *info = (const stbtt_fontinfo *)tf->stb_info;
    uint16_t want = (style != NULL && style->size_px > 0u) ? style->size_px : 24u;
    if (want < 8u) want = 8u;
    if (want > 256u) want = 256u;

    for (uint32_t i = 0u; i < tf->face_count; i++) {
        if (tf->faces[i].size_px == want) {
            return &tf->faces[i].face;
        }
    }

    uint32_t idx = tf->face_count;
    if (idx < RD_TTF_MAX_FACES) {
        tf->face_count++;
    } else {
        uint32_t best = 0u;
        uint32_t best_d = UINT32_MAX;
        for (uint32_t i = 0u; i < tf->face_count; i++) {
            uint32_t d = (tf->faces[i].size_px > want)
                       ? ((uint32_t)tf->faces[i].size_px - (uint32_t)want)
                       : ((uint32_t)want - (uint32_t)tf->faces[i].size_px);
            if (d < best_d) {
                best_d = d;
                best = i;
            }
        }
        return &tf->faces[best].face;
    }

    rd_ttf_face_slot_t *s = &tf->faces[idx];
    s->owner   = tf;
    s->size_px = want;

    float scale = stbtt_ScaleForMappingEmToPixels(info, (float)want);
    if (scale <= 0.0f) {
        scale = stbtt_ScaleForPixelHeight(info, (float)want);
    }
    s->scale = scale;

    int asc  = (int)ceilf((float)tf->raw_ascent * scale);
    int desc = (int)ceilf((float)(-tf->raw_descent) * scale);
    int lgap = (int)floorf((float)tf->raw_line_gap * scale + 0.5f);
    int lh   = asc + desc + (lgap > 0 ? lgap : 0);
    if (lh < (int)want) {
        lh = (int)want;
    }

    s->face.size_px         = want;
    s->face.line_height     = (int16_t)lh;
    s->face.ascent          = (int16_t)asc;
    s->face.em_width        = (int16_t)want;
    s->face.real_styles     = 0u;
    s->face.measure_advance = ttf_face_measure;
    s->face.get_glyph       = ttf_face_get_glyph;
    s->face.prewarm         = ttf_face_prewarm;
    s->face.ctx             = s;

    int16_t cjk_em = ttf_face_measure(s, 0x4E2Du); /* '中' */
    if (cjk_em > 0) {
        s->face.em_width = cjk_em;
    }
    return &s->face;
}

ikb_err_t rd_ttf_font_open_mem(rd_ttf_font_t *tf, const uint8_t *data, size_t size,
                               bool copy_data, rd_font_t *out_font) {
    if (tf == NULL || data == NULL || size < 32u || out_font == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    memset(tf, 0, sizeof(*tf));

    uint8_t *buf = (uint8_t *)data;
    if (copy_data) {
        buf = (uint8_t *)malloc(size);
        if (buf == NULL) {
            return IKB_ERR_NOMEM;
        }
        memcpy(buf, data, size);
    }

    stbtt_fontinfo *info = (stbtt_fontinfo *)calloc(1u, sizeof(stbtt_fontinfo));
    if (info == NULL) {
        if (copy_data) free(buf);
        return IKB_ERR_NOMEM;
    }

    int font_off = stbtt_GetFontOffsetForIndex(buf, 0);
    if (font_off < 0 || !stbtt_InitFont(info, buf, font_off)) {
        free(info);
        if (copy_data) free(buf);
        return IKB_ERR_FORMAT;
    }

    tf->ttf_data  = buf;
    tf->ttf_size  = size;
    tf->owns_data = copy_data;
    tf->stb_info  = info;
    stbtt_GetFontVMetrics(info, &tf->raw_ascent, &tf->raw_descent, &tf->raw_line_gap);

    out_font->resolve = ttf_font_resolve;
    out_font->ctx     = tf;
    return IKB_OK;
}

ikb_err_t rd_ttf_font_open_file(rd_ttf_font_t *tf, const char *path, rd_font_t *out_font) {
    if (tf == NULL || path == NULL || out_font == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return IKB_ERR_IO;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return IKB_ERR_IO;
    }
    long fsz = ftell(fp);
    if (fsz <= 32 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return IKB_ERR_FORMAT;
    }

    size_t sz = (size_t)fsz;
    uint8_t *buf = (uint8_t *)malloc(sz);
    if (buf == NULL) {
        fclose(fp);
        return IKB_ERR_NOMEM;
    }
    if (fread(buf, 1u, sz, fp) != sz) {
        free(buf);
        fclose(fp);
        return IKB_ERR_IO;
    }
    fclose(fp);

    ikb_err_t err = rd_ttf_font_open_mem(tf, buf, sz, false, out_font);
    if (err != IKB_OK) {
        free(buf);
        return err;
    }
    tf->owns_data = true;
    return IKB_OK;
}

void rd_ttf_font_close(rd_ttf_font_t *tf) {
    if (tf == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < RD_TTF_GLYPH_CACHE_CAP; i++) {
        free(tf->glyph_cache[i].bitmap);
    }
    free(tf->stb_info);
    if (tf->owns_data) {
        free(tf->ttf_data);
    }
    memset(tf, 0, sizeof(*tf));
}
