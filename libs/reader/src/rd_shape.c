#include "rd_internal.h"

/* -------------------------------------------------------------------------
 * O(log N) binary search helpers over IKC1 wire tables
 * ------------------------------------------------------------------------- */
uint32_t rd_lower_bound_span(const ikc_chapter_view_t *view, uint32_t min_offset) {
    if (view == NULL || view->span_count == 0u) {
        return 0u;
    }
    uint32_t lo = 0u;
    uint32_t hi = view->span_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        ikb_span_t sp;
        if (ikc_view_span(view, mid, &sp) != IKB_OK) {
            break;
        }
        if (sp.text_offset < min_offset) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return lo;
}

uint16_t rd_lower_bound_footnote(const ikc_chapter_view_t *view, uint32_t min_offset) {
    if (view == NULL || view->footnote_count == 0u) {
        return 0u;
    }
    uint16_t lo = 0u;
    uint16_t hi = view->footnote_count;
    while (lo < hi) {
        uint16_t mid = (uint16_t)(lo + (hi - lo) / 2u);
        ikb_footnote_t fn;
        if (ikc_view_footnote(view, mid, &fn, NULL) != IKB_OK) {
            break;
        }
        if (fn.text_offset < min_offset) {
            lo = (uint16_t)(mid + 1u);
        } else {
            hi = mid;
        }
    }
    return lo;
}

uint16_t rd_lower_bound_image(const ikc_chapter_view_t *view, uint32_t min_offset) {
    if (view == NULL || view->image_count == 0u) {
        return 0u;
    }
    uint16_t lo = 0u;
    uint16_t hi = view->image_count;
    while (lo < hi) {
        uint16_t mid = (uint16_t)(lo + (hi - lo) / 2u);
        ikb_image_info_t img;
        if (ikc_view_image(view, mid, &img, NULL) != IKB_OK) {
            break;
        }
        if (img.text_offset < min_offset) {
            lo = (uint16_t)(mid + 1u);
        } else {
            hi = mid;
        }
    }
    return lo;
}

uint8_t rd_inline_style_at(const ikc_chapter_view_t *view,
                           uint32_t first_span_idx,
                           uint32_t byte_pos,
                           uint8_t base_flags) {
    uint8_t flags = base_flags;
    if (view == NULL) {
        return flags;
    }
    for (uint32_t i = first_span_idx; i < view->span_count; i++) {
        ikb_span_t sp;
        if (ikc_view_span(view, i, &sp) != IKB_OK) {
            break;
        }
        if (sp.text_offset > byte_pos) {
            break;
        }
        if (sp.kind >= 16u && sp.kind <= 22u && byte_pos < sp.text_offset + sp.length) {
            switch (sp.kind) {
                case (uint8_t)IKB_SPAN_BOLD:        flags = (uint8_t)(flags | (uint8_t)RD_STYLE_BOLD); break;
                case (uint8_t)IKB_SPAN_ITALIC:      flags = (uint8_t)(flags | (uint8_t)RD_STYLE_ITALIC); break;
                case (uint8_t)IKB_SPAN_UNDERLINE:   flags = (uint8_t)(flags | (uint8_t)RD_STYLE_UNDERLINE); break;
                case (uint8_t)IKB_SPAN_STRIKE:      flags = (uint8_t)(flags | (uint8_t)RD_STYLE_STRIKE); break;
                case (uint8_t)IKB_SPAN_INLINE_CODE: flags = (uint8_t)(flags | (uint8_t)RD_STYLE_CODE); break;
                case (uint8_t)IKB_SPAN_SUP:         flags = (uint8_t)(flags | (uint8_t)RD_STYLE_SUP); break;
                case (uint8_t)IKB_SPAN_SUB:         flags = (uint8_t)(flags | (uint8_t)RD_STYLE_SUB); break;
                default: break;
            }
        }
    }
    return flags;
}

const rd_face_t *rd_resolve_face(const rd_font_t *font, uint16_t base_size_px,
                                 uint8_t style_flags, uint8_t heading_level,
                                 const rd_face_t *fallback_face) {
    if (font == NULL || font->resolve == NULL) {
        return fallback_face;
    }
    rd_text_style_t st;
    st.flags         = style_flags;
    st.heading_level = heading_level;
    st.size_px       = rd_style_target_size(base_size_px, style_flags, heading_level);
    const rd_face_t *f = font->resolve(font->ctx, &st);
    return (f != NULL) ? f : fallback_face;
}

/* -------------------------------------------------------------------------
 * Pure-integer image dimension calculators (design.md §8.3(2)#8)
 * ------------------------------------------------------------------------- */
void rd_calc_inline_image_box(const rd_layout_cfg_t *cfg,
                              const rd_face_t *face,
                              const ikb_image_info_t *img,
                              uint16_t *out_w,
                              uint16_t *out_h,
                              bool *out_is_alt,
                              bool *out_hidden) {
    *out_w      = 0u;
    *out_h      = 0u;
    *out_is_alt = false;
    *out_hidden = false;

    if (cfg->image_mode == (uint8_t)RD_IMAGE_HIDDEN) {
        *out_hidden = true;
        return;
    }

    uint32_t em = (face != NULL && face->em_width > 0) ? (uint32_t)face->em_width : (uint32_t)cfg->base_size_px;
    uint32_t lh = (face != NULL && face->line_height > 0) ? (uint32_t)face->line_height : em;
    if (em == 0u) {
        em = 16u;
    }
    if (lh == 0u) {
        lh = 16u;
    }

    if (img->pixel_fmt == (uint8_t)IKB_PIX_NONE
        || cfg->image_mode == (uint8_t)RD_IMAGE_ALT_ONLY
        || img->enc_w == 0u
        || img->enc_h == 0u) {
        /* §8.3(2)#8: inline missing / alt placeholder is 1 em wide */
        uint32_t box_h = (em <= lh) ? em : lh;
        *out_w      = (uint16_t)((em > 65535u) ? 65535u : em);
        *out_h      = (uint16_t)((box_h > 65535u) ? 65535u : box_h);
        *out_is_alt = true;
        return;
    }

    /* Proportional clamp to h <= line_height * 12 / 10 and w <= em_width * 4 */
    uint32_t max_h = (lh * 12u) / 10u;
    uint32_t max_w = em * 4u;
    if (max_h == 0u) {
        max_h = 1u;
    }
    if (max_w == 0u) {
        max_w = 1u;
    }

    uint32_t w = (uint32_t)img->enc_w;
    uint32_t h = (uint32_t)img->enc_h;
    if (h > max_h) {
        w = (uint32_t)(((uint64_t)w * (uint64_t)max_h + (uint64_t)(h / 2u)) / (uint64_t)h);
        h = max_h;
    }
    if (w > max_w) {
        h = (uint32_t)(((uint64_t)h * (uint64_t)max_w + (uint64_t)(w / 2u)) / (uint64_t)w);
        w = max_w;
    }
    if (w == 0u) {
        w = 1u;
    }
    if (h == 0u) {
        h = 1u;
    }
    if (w > 65535u) {
        w = 65535u;
    }
    if (h > 65535u) {
        h = 65535u;
    }
    *out_w = (uint16_t)w;
    *out_h = (uint16_t)h;
}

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
                             bool *out_hidden) {
    *out_w         = 0u;
    *out_h         = 0u;
    *out_is_alt    = false;
    *out_full_page = false;
    *out_hidden    = false;

    if (cfg->image_mode == (uint8_t)RD_IMAGE_HIDDEN
        || cfg->image_mode == (uint8_t)RD_IMAGE_INLINE_ONLY) {
        *out_hidden = true;
        return;
    }

    bool full_page = (img->flags & IKB_IMG_FLAG_FULL_PAGE) != 0u;
    bool is_none   = (img->pixel_fmt == (uint8_t)IKB_PIX_NONE);
    bool alt_only  = is_none || (cfg->image_mode == (uint8_t)RD_IMAGE_ALT_ONLY);

    if (full_page) {
        *out_full_page = true;
        *out_is_alt    = alt_only;
        if (!is_none && img->enc_w > 0u && img->enc_h > 0u) {
            /* Fit into full (viewport_w, viewport_h) preserving aspect ratio */
            uint32_t vw = (uint32_t)cfg->viewport_w;
            uint32_t vh = (uint32_t)cfg->viewport_h;
            uint32_t ew = (uint32_t)img->enc_w;
            uint32_t eh = (uint32_t)img->enc_h;
            uint32_t w  = vw;
            uint32_t h  = (uint32_t)(((uint64_t)eh * (uint64_t)vw + (uint64_t)(ew / 2u)) / (uint64_t)ew);
            if (h > vh) {
                h = vh;
                w = (uint32_t)(((uint64_t)ew * (uint64_t)vh + (uint64_t)(eh / 2u)) / (uint64_t)eh);
            }
            if (w == 0u) w = 1u;
            if (h == 0u) h = 1u;
            *out_w = (uint16_t)w;
            *out_h = (uint16_t)h;
        } else {
            *out_w = cfg->viewport_w;
            *out_h = cfg->viewport_h;
        }
        return;
    }

    uint32_t aw = (avail_w > 0) ? (uint32_t)avail_w : 1u;
    uint32_t max_h = (eff_max_image_h > 0u) ? (uint32_t)eff_max_image_h : aw;

    uint32_t ref_w = (uint32_t)img->enc_w;
    uint32_t ref_h = (uint32_t)img->enc_h;
    if (is_none) {
        if (img->orig_w > 0u && img->orig_h > 0u) {
            ref_w = (uint32_t)img->orig_w;
            ref_h = (uint32_t)img->orig_h;
        } else {
            uint32_t em = (normal_em_width > 0) ? (uint32_t)normal_em_width : 24u;
            uint32_t lh = (normal_line_height > 0) ? (uint32_t)normal_line_height : 32u;
            ref_w = (em * 10u <= aw) ? (em * 10u) : aw;
            ref_h = lh * 3u;
        }
    }

    if (ref_w == 0u) ref_w = aw;
    if (ref_h == 0u) ref_h = (uint32_t)((normal_line_height > 0) ? normal_line_height * 2 : 48);

    /* draw_w = min(avail_w, enc_w) (never upscale), then clamp by max_image_h */
    uint32_t w = (ref_w < aw) ? ref_w : aw;
    uint32_t h = (uint32_t)(((uint64_t)ref_h * (uint64_t)w + (uint64_t)(ref_w / 2u)) / (uint64_t)ref_w);
    if (h > max_h) {
        h = max_h;
        w = (uint32_t)(((uint64_t)ref_w * (uint64_t)max_h + (uint64_t)(ref_h / 2u)) / (uint64_t)ref_h);
    }
    if (w == 0u) w = 1u;
    if (h == 0u) h = 1u;

    *out_w      = (uint16_t)w;
    *out_h      = (uint16_t)h;
    *out_is_alt = alt_only;
}

/* -------------------------------------------------------------------------
 * Shared deterministic single-line shaper (design.md §8.3(4))
 * Stack usage per call: < 256 B.
 * ------------------------------------------------------------------------- */
static uint32_t find_para_start(const uint8_t *text, uint32_t offset) {
    uint32_t p = offset;
    while (p > 0u && text[p - 1u] != (uint8_t)'\n') {
        p--;
    }
    return p;
}

static uint32_t find_para_end(const uint8_t *text, uint32_t text_len, uint32_t offset) {
    uint32_t p = offset;
    while (p < text_len && text[p] != (uint8_t)'\n') {
        p++;
    }
    return p;
}

static bool peek_next_visible_scalar(const uint8_t *text, uint32_t pos, uint32_t para_end,
                                     uint32_t *out_cp) {
    uint32_t cur = pos;
    while (cur < para_end) {
        uint32_t cp = 0u;
        size_t adv = rd_utf8_decode_one(text + cur, (size_t)(para_end - cur), &cp);
        if (adv == 0u) {
            return false;
        }
        if (rd_is_default_ignorable(cp) || cp == 0x00ADu) {
            cur += (uint32_t)adv;
            continue;
        }
        if (cp == 0x2028u || cp == 0xFFFCu) {
            return false;
        }
        *out_cp = cp;
        return true;
    }
    return false;
}

static bool peek_prev_visible_scalar(const uint8_t *text, uint32_t para_start, uint32_t pos,
                                     uint32_t *out_cp) {
    uint32_t cur = pos;
    while (cur > para_start) {
        uint32_t back = cur - 1u;
        while (back > para_start && (text[back] & 0xC0u) == 0x80u) {
            back--;
        }
        uint32_t cp = 0u;
        size_t adv = rd_utf8_decode_one(text + back, (size_t)(cur - back), &cp);
        if (adv == 0u) {
            return false;
        }
        if (rd_is_default_ignorable(cp) || cp == 0x00ADu) {
            cur = back;
            continue;
        }
        if (cp == 0x2028u || cp == 0xFFFCu) {
            return false;
        }
        *out_cp = cp;
        return true;
    }
    return false;
}

typedef struct {
    const rd_layout_t     *layout;
    const rd_item_t       *item;
    const rd_font_t       *font;
    const rd_face_t       *base_face;
    const rd_shape_cb_t   *cb;
    void                  *cb_ctx;
    uint32_t               para_start;
    uint32_t               para_end;
    uint32_t               first_span_idx;
    int32_t                cur_dx;
    int32_t                space_slack;
    int32_t                cjk_slack;
    uint16_t               space_total;
    uint16_t               cjk_gap_total;
    uint16_t               space_idx;
    uint16_t               cjk_gap_idx;
    int16_t                max_face_h;
    int16_t                max_ascent;
    int16_t                max_img_h;
    int16_t                line_h;
    int16_t                line_baseline_y;
    uint32_t               prev_cp;
    uint8_t                prev_unit;
    uint8_t                base_flags;
    bool                   is_code;
    bool                   has_prev_visible;
    bool                   seen_non_space;
    bool                   emit;
} rd_shape_state_t;

static void shape_step_unit(rd_shape_state_t *st,
                            uint8_t cur_unit,
                            uint32_t cur_cp,
                            bool is_fn_first,
                            int16_t raw_adv,
                            bool is_stretch_space,
                            int16_t *out_x,
                            int16_t *out_eff_adv) {
    if (st->has_prev_visible && st->prev_unit != (uint8_t)RD_UNIT_TAB) {
        if (!st->is_code && st->layout->cfg.letter_gap != 0) {
            st->cur_dx += (int32_t)st->layout->cfg.letter_gap;
            if (st->cur_dx < 0) {
                st->cur_dx = 0;
            }
        }
        if (!st->is_code && st->layout->eff_cjk_latin_gap > 0) {
            bool cjk_word = (st->prev_unit == (uint8_t)RD_UNIT_CJK && cur_unit == (uint8_t)RD_UNIT_WORD)
                         || (st->prev_unit == (uint8_t)RD_UNIT_WORD && cur_unit == (uint8_t)RD_UNIT_CJK);
            if (cjk_word) {
                st->cur_dx += (int32_t)st->layout->eff_cjk_latin_gap;
            }
        }

        bool cjk_elig = !st->is_code
                     && !is_fn_first
                     && st->prev_unit != (uint8_t)RD_UNIT_SPACE
                     && cur_unit != (uint8_t)RD_UNIT_SPACE
                     && !(st->prev_unit == (uint8_t)RD_UNIT_WORD && cur_unit == (uint8_t)RD_UNIT_WORD)
                     && !rd_is_indivisible_pair(st->prev_cp, cur_cp)
                     && (st->prev_unit == (uint8_t)RD_UNIT_CJK
                         || cur_unit == (uint8_t)RD_UNIT_CJK
                         || st->prev_unit == (uint8_t)RD_UNIT_IMAGE
                         || cur_unit == (uint8_t)RD_UNIT_IMAGE
                         || rd_is_fullwidth_punct(st->prev_cp)
                         || rd_is_fullwidth_punct(cur_cp));
        if (cjk_elig) {
            if (st->emit && st->cjk_slack > 0 && st->cjk_gap_total > 0u) {
                uint32_t j = (uint32_t)st->cjk_gap_idx;
                uint32_t tot = (uint32_t)st->cjk_gap_total;
                uint32_t slk = (uint32_t)st->cjk_slack;
                int32_t add = (int32_t)(((j + 1u) * slk) / tot - (j * slk) / tot);
                st->cur_dx += add;
            }
            st->cjk_gap_idx++;
        }
    }

    int32_t x_px = (int32_t)st->item->x + st->cur_dx;
    int32_t eff_adv = (raw_adv > 0) ? (int32_t)raw_adv : 0;

    if (is_stretch_space) {
        if (st->emit && st->space_slack > 0 && st->space_total > 0u) {
            uint32_t si = (uint32_t)st->space_idx;
            uint32_t tot = (uint32_t)st->space_total;
            uint32_t slk = (uint32_t)st->space_slack;
            int32_t add_s = (int32_t)(((si + 1u) * slk) / tot - (si * slk) / tot);
            eff_adv += add_s;
        }
        st->space_idx++;
    }

    st->cur_dx += eff_adv;
    st->has_prev_visible = true;
    st->prev_unit = cur_unit;
    st->prev_cp   = cur_cp;
    if (cur_unit != (uint8_t)RD_UNIT_SPACE) {
        st->seen_non_space = true;
    }

    *out_x       = (int16_t)x_px;
    *out_eff_adv = (int16_t)eff_adv;
}

static int16_t shape_baseline_for_style(const rd_shape_state_t *st, uint8_t style_flags) {
    int32_t by = (int32_t)st->line_baseline_y;
    if ((style_flags & (uint8_t)RD_STYLE_SUP) != 0u) {
        by -= ((int32_t)st->max_ascent * 35) / 100;
    } else if ((style_flags & (uint8_t)RD_STYLE_SUB) != 0u) {
        by += ((int32_t)st->max_ascent * 20) / 100;
    }
    return (int16_t)by;
}

static void shape_emit_footnotes_at(rd_shape_state_t *st,
                                    uint16_t *inout_fn_cursor,
                                    uint32_t pos) {
    const ikc_chapter_view_t *view = st->layout->view;
    while (*inout_fn_cursor < view->footnote_count) {
        ikb_footnote_t fn;
        if (ikc_view_footnote(view, *inout_fn_cursor, &fn, NULL) != IKB_OK) {
            break;
        }
        if (fn.text_offset > pos) {
            break;
        }
        uint16_t fn_idx = *inout_fn_cursor;
        (*inout_fn_cursor)++;
        if (fn.text_offset < pos) {
            continue;
        }

        uint32_t marker_cps[10];
        uint8_t n_cps = rd_format_footnote_marker(fn_idx, st->layout->cfg.footnote_style, marker_cps);
        if (n_cps == 0u) {
            continue;
        }

        uint32_t style_pos = (pos > st->para_start) ? (pos - 1u) : pos;
        uint8_t inherited = rd_inline_style_at(view, st->first_span_idx, style_pos, st->base_flags);
        inherited = (uint8_t)(inherited & (uint8_t)~(RD_STYLE_SUB | RD_STYLE_UNDERLINE | RD_STYLE_STRIKE));
        uint8_t fn_flags = (uint8_t)(inherited | (uint8_t)RD_STYLE_SUP);
        const rd_face_t *fn_face = rd_resolve_face(st->font, st->layout->cfg.base_size_px,
                                                   fn_flags, st->item->heading_level, st->base_face);
        if (fn_face != NULL) {
            if (fn_face->line_height > st->max_face_h) {
                st->max_face_h = fn_face->line_height;
            }
            if (fn_face->ascent > st->max_ascent) {
                st->max_ascent = fn_face->ascent;
            }
        }

        for (uint8_t k = 0u; k < n_cps; k++) {
            int16_t adv = (fn_face != NULL && fn_face->measure_advance != NULL)
                        ? fn_face->measure_advance(fn_face->ctx, marker_cps[k])
                        : (int16_t)(st->layout->normal_em_width / 2);
            int16_t gx = 0;
            int16_t eff_adv = 0;
            /* Entire footnote marker is indivisible & glued to preceding unit */
            shape_step_unit(st, (uint8_t)RD_UNIT_PUNCT, marker_cps[k], true, adv, false, &gx, &eff_adv);
            if (st->emit && st->cb != NULL && st->cb->on_glyph != NULL && fn_face != NULL) {
                int16_t by = shape_baseline_for_style(st, fn_flags);
                st->cb->on_glyph(gx, by, eff_adv, marker_cps[k], fn_face, fn_flags, st->cb_ctx);
            }
        }
    }
}

static void shape_run_pass(rd_shape_state_t *st) {
    const ikc_chapter_view_t *view = st->layout->view;
    const uint8_t *text = (const uint8_t *)view->text;
    const uint32_t start = st->item->text_offset;
    const uint32_t end   = start + st->item->text_len;

    const bool inc_start_fn = (st->item->flags & RD_ITEM_FLAG_INC_START_FN) != 0u;
    const bool inc_end_fn   = (st->item->flags & RD_ITEM_FLAG_INC_END_FN) != 0u;
    const bool soft_hyphen  = (st->item->flags & RD_ITEM_FLAG_SOFT_HYPHEN) != 0u;

    uint16_t fn_cursor  = rd_lower_bound_footnote(view, start);
    uint16_t img_cursor = rd_lower_bound_image(view, start);

    uint32_t prev_scalar = 0u;
    bool has_prev_scalar = peek_prev_visible_scalar(text, st->para_start, start, &prev_scalar);

    st->cur_dx           = 0;
    st->space_idx        = 0u;
    st->cjk_gap_idx      = 0u;
    st->prev_cp          = 0u;
    st->prev_unit        = (uint8_t)RD_UNIT_NONE;
    st->has_prev_visible = false;
    st->seen_non_space   = false;

    uint32_t pos = start;
    if (inc_start_fn) {
        shape_emit_footnotes_at(st, &fn_cursor, start);
    } else {
        while (fn_cursor < view->footnote_count) {
            ikb_footnote_t fn;
            if (ikc_view_footnote(view, fn_cursor, &fn, NULL) != IKB_OK || fn.text_offset > start) {
                break;
            }
            fn_cursor++;
        }
    }

    while (pos < end) {
        if (pos > start) {
            shape_emit_footnotes_at(st, &fn_cursor, pos);
        }

        uint32_t cp = 0u;
        size_t adv_bytes = rd_utf8_decode_one(text + pos, (size_t)(end - pos), &cp);
        if (adv_bytes == 0u) {
            break;
        }
        uint32_t next_pos = pos + (uint32_t)adv_bytes;

        /* §4.5 rule 9: default-ignorable scalars have zero width and emit no glyph */
        if (rd_is_default_ignorable(cp)) {
            pos = next_pos;
            continue;
        }

        /* U+00AD soft hyphen: zero-width unless broken right at line end */
        if (cp == 0x00ADu) {
            if (soft_hyphen && next_pos == end) {
                cp = 0x002Du; /* render trailing '-' */
            } else {
                pos = next_pos;
                continue;
            }
        }

        uint8_t style_flags = rd_inline_style_at(view, st->first_span_idx, pos, st->base_flags);
        const rd_face_t *face = rd_resolve_face(st->font, st->layout->cfg.base_size_px,
                                                style_flags, st->item->heading_level, st->base_face);
        if (face != NULL) {
            if (face->line_height > st->max_face_h) {
                st->max_face_h = face->line_height;
            }
            if (face->ascent > st->max_ascent) {
                st->max_ascent = face->ascent;
            }
        }

        if (cp == 0x0009u) {
            /* Tab inside CODE_BLOCK: expand to next 4-space tab stop */
            int16_t sp_w = (face != NULL && face->measure_advance != NULL)
                         ? face->measure_advance(face->ctx, 0x0020u)
                         : (int16_t)(st->layout->normal_em_width / 2);
            if (sp_w <= 0) {
                sp_w = 8;
            }
            int32_t tab_px = (int32_t)sp_w * 4;
            int32_t next_dx = ((st->cur_dx / tab_px) + 1) * tab_px;
            st->cur_dx           = next_dx;
            st->has_prev_visible = true;
            st->prev_unit        = (uint8_t)RD_UNIT_TAB;
            st->prev_cp          = cp;
            prev_scalar          = cp;
            has_prev_scalar      = true;
            pos                  = next_pos;
            continue;
        }

        if (cp == 0xFFFCu) {
            /* Inline U+FFFC image placeholder */
            while (img_cursor < view->image_count) {
                ikb_image_info_t img;
                if (ikc_view_image(view, img_cursor, &img, NULL) != IKB_OK) {
                    break;
                }
                if (img.text_offset >= pos) {
                    if (img.text_offset == pos && (img.flags & IKB_IMG_FLAG_IS_INLINE) != 0u) {
                        uint16_t dw = 0u;
                        uint16_t dh = 0u;
                        bool is_alt = false;
                        bool hidden = false;
                        rd_calc_inline_image_box(&st->layout->cfg, face, &img, &dw, &dh, &is_alt, &hidden);
                        if (!hidden && dw > 0u && dh > 0u) {
                            if ((int16_t)dh > st->max_img_h) {
                                st->max_img_h = (int16_t)dh;
                            }
                            int16_t ix = 0;
                            int16_t eff_adv = 0;
                            shape_step_unit(st, (uint8_t)RD_UNIT_IMAGE, cp, false, (int16_t)dw, false, &ix, &eff_adv);
                            if (st->emit && st->cb != NULL && st->cb->on_inline_image != NULL) {
                                int16_t iy = (int16_t)((int32_t)st->item->y + ((int32_t)st->line_h - (int32_t)dh) / 2);
                                st->cb->on_inline_image(ix, iy, dw, dh, img_cursor, &img, is_alt, st->cb_ctx);
                            }
                        }
                        img_cursor++;
                    }
                    break;
                }
                img_cursor++;
            }
            has_prev_scalar = false;
            pos = next_pos;
            continue;
        }

        uint32_t next_scalar = 0u;
        bool has_next_scalar = rd_word_needs_lookahead(cp)
                            && peek_next_visible_scalar(text, next_pos, st->para_end, &next_scalar);

        uint8_t cur_unit = (uint8_t)RD_UNIT_PUNCT;
        if (cp == 0x0020u) {
            cur_unit = (uint8_t)RD_UNIT_SPACE;
        } else if (rd_is_word_char_ctx(cp, prev_scalar, has_prev_scalar, next_scalar, has_next_scalar)) {
            cur_unit = (uint8_t)RD_UNIT_WORD;
        } else if (rd_is_cjk_char(cp)) {
            cur_unit = (uint8_t)RD_UNIT_CJK;
        }

        bool is_stretch_space = (!st->is_code && cur_unit == (uint8_t)RD_UNIT_SPACE && st->seen_non_space);
        int16_t adv = (face != NULL && face->measure_advance != NULL)
                    ? face->measure_advance(face->ctx, cp)
                    : st->layout->normal_em_width;
        int16_t gx = 0;
        int16_t eff_adv = 0;
        shape_step_unit(st, cur_unit, cp, false, adv, is_stretch_space, &gx, &eff_adv);

        if (st->emit && st->cb != NULL && st->cb->on_glyph != NULL && face != NULL) {
            int16_t by = shape_baseline_for_style(st, style_flags);
            st->cb->on_glyph(gx, by, eff_adv, cp, face, style_flags, st->cb_ctx);
        }

        prev_scalar     = cp;
        has_prev_scalar = true;
        pos             = next_pos;
    }

    if (end > start && inc_end_fn) {
        shape_emit_footnotes_at(st, &fn_cursor, end);
    }
}

ikb_err_t rd_shape_line_ex(const rd_layout_t *layout, const rd_item_t *item,
                           const rd_font_t *font, const rd_para_bounds_t *para,
                           const rd_shape_cb_t *cb,
                           void *ctx, rd_line_metrics_t *out_metrics) {
    if (layout == NULL || layout->view == NULL || item == NULL || font == NULL || font->resolve == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (item->kind != (uint8_t)RD_ITEM_TEXT_LINE) {
        return IKB_ERR_INVALID_ARG;
    }

    const ikc_chapter_view_t *view = layout->view;
    if (item->text_offset > view->text_size
        || item->text_len > view->text_size - item->text_offset) {
        return IKB_ERR_FORMAT;
    }

    rd_shape_state_t st;
    memset(&st, 0, sizeof(st));
    st.layout  = layout;
    st.item    = item;
    st.font    = font;
    st.cb      = cb;
    st.cb_ctx  = ctx;
    st.is_code = (item->flags & RD_ITEM_FLAG_CODE_BLOCK) != 0u;

    if (item->heading_level > 0u) {
        st.base_flags = (uint8_t)((uint8_t)RD_STYLE_HEADING | (uint8_t)RD_STYLE_BOLD);
    } else if (st.is_code) {
        st.base_flags = (uint8_t)RD_STYLE_CODE;
    } else {
        st.base_flags = (uint8_t)RD_STYLE_NORMAL;
    }

    st.base_face = rd_resolve_face(font, layout->cfg.base_size_px,
                                   st.base_flags, item->heading_level, NULL);
    if (st.base_face == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    st.max_face_h = st.base_face->line_height;
    st.max_ascent = st.base_face->ascent;
    st.max_img_h  = 0;

    const uint8_t *text = (const uint8_t *)view->text;
    st.para_start     = para ? para->start : find_para_start(text, item->text_offset);
    st.para_end       = para ? para->end : find_para_end(text, view->text_size, item->text_offset + item->text_len);
    st.first_span_idx = rd_lower_bound_span(view, st.para_start);

    /* Pass 1: measure raw width, vertical metrics, and stretchable gap counts */
    st.emit = false;
    shape_run_pass(&st);

    int16_t face_h = (st.max_face_h > 0) ? st.max_face_h : layout->normal_line_height;
    int16_t line_h = (st.max_img_h > face_h) ? st.max_img_h : face_h;
    if (item->h > line_h) {
        line_h = item->h;
    }

    st.line_h          = line_h;
    st.line_baseline_y = (int16_t)((int32_t)item->y + ((int32_t)line_h - (int32_t)face_h) / 2 + (int32_t)st.max_ascent);
    st.space_total     = st.space_idx;
    st.cjk_gap_total   = st.cjk_gap_idx;

    if ((item->flags & RD_ITEM_FLAG_JUSTIFY) != 0u && item->extra_px > 0) {
        int32_t slack = (int32_t)item->extra_px;
        int32_t max_per_sp = (int32_t)layout->normal_em_width / 2;
        int32_t max_sp_tot = (int32_t)st.space_total * max_per_sp;
        st.space_slack = (slack <= max_sp_tot) ? slack : max_sp_tot;
        st.cjk_slack   = (st.cjk_gap_total > 0u) ? (slack - st.space_slack) : 0;
    }

    int32_t final_w = st.cur_dx + st.space_slack + st.cjk_slack;
    if (final_w > 32767) {
        final_w = 32767;
    }

    /* Pass 2: emit exact glyph and inline-image positions when callback is requested */
    if (cb != NULL) {
        st.emit = true;
        shape_run_pass(&st);
    }

    if (out_metrics != NULL) {
        out_metrics->total_w       = (int16_t)final_w;
        out_metrics->line_h        = line_h;
        out_metrics->ascent        = st.max_ascent;
        out_metrics->space_count   = st.space_total;
        out_metrics->cjk_gap_count = st.cjk_gap_total;
    }
    return IKB_OK;
}

ikb_err_t rd_shape_line(const rd_layout_t *layout, const rd_item_t *item,
                        const rd_font_t *font, const rd_shape_cb_t *cb,
                        void *ctx, int16_t *out_total_w) {
    rd_line_metrics_t m;
    ikb_err_t err = rd_shape_line_ex(layout, item, font, NULL, cb, ctx, &m);
    if (err != IKB_OK) {
        return err;
    }
    if (out_total_w != NULL) {
        *out_total_w = m.total_w;
    }
    return IKB_OK;
}
