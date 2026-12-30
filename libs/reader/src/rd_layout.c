#include "rd_internal.h"

/* -------------------------------------------------------------------------
 * A token is consumed as soon as the line breaker sees its successor.
 * Only cursors at candidate breaks are saved, even for a very long line.
 * ------------------------------------------------------------------------- */
typedef enum {
    RD_TOK_CHAR        = 1,
    RD_TOK_FOOTNOTE    = 2,
    RD_TOK_IMAGE       = 3,
    RD_TOK_TAB         = 4,
    RD_TOK_SOFT_HYPHEN = 5
} rd_tok_kind_t;

#define RD_TOK_FLAG_NO_START        (1u << 0)
#define RD_TOK_FLAG_NO_END          (1u << 1)
#define RD_TOK_FLAG_HANGABLE        (1u << 2)

typedef struct {
    uint32_t text_off;
    uint32_t cp;
    int16_t  adv_w;
    uint8_t  byte_len;
    uint8_t  tok_kind;
    uint8_t  unit_kind;
    uint8_t  flags;
} rd_tok_t;

/* A cursor describes the next unread token. Footnotes advance fn_cursor
 * without advancing pos, so a saved cursor also works at a zero-byte marker. */
typedef struct {
    uint32_t pos;
    uint32_t prev_scalar;
    uint32_t prev_token_cp;
    uint16_t fn_cursor;
    uint16_t img_cursor;
} rd_cursor_t;

typedef struct {
    rd_cursor_t after;
    rd_tok_t    end;    /* last token after trimming trailing spaces */
} rd_break_t;

typedef struct {
    rd_item_t  item;
    rd_break_t earlier; /* previous legal break, for the orphan guard */
    int16_t    avail_w;
    bool       lone_cjk;
} rd_line_t;

typedef struct {
    rd_layout_t     *layout;
    const rd_font_t *font;
    const rd_face_t *normal_face;
    rd_para_bounds_t para;
    rd_line_t        lines[2]; /* pending and current, reused for every paragraph */

    int32_t          content_top;
    int32_t          content_bottom;
    int32_t          cur_y;
    uint32_t         cur_page_start_item;
    bool             page_has_items;
    bool             page_has_non_heading;
    bool             prev_was_heading;
    bool             prev_was_code;

    /* Heading keep-with-next tracking */
    bool             pending_heading_keep;
    bool             heading_pushed_once;
    uint32_t         keep_heading_first_item;
} rd_build_ctx_t;

/* -------------------------------------------------------------------------
 * Dynamic array growth helpers via ikb_alloc_t
 * ------------------------------------------------------------------------- */
static ikb_err_t grow_array(const ikb_alloc_t *alloc, void **inout_ptr,
                            uint32_t *inout_cap, uint32_t min_need, size_t elem_size) {
    if (*inout_cap >= min_need) {
        return IKB_OK;
    }
    uint32_t new_cap = (*inout_cap == 0u) ? 64u : *inout_cap;
    while (new_cap < min_need) {
        if (new_cap > UINT32_MAX / 2u) {
            new_cap = min_need;
            break;
        }
        new_cap *= 2u;
    }
    size_t new_bytes = 0u;
    if (!rd_mul_size((size_t)new_cap, elem_size, &new_bytes)) {
        return IKB_ERR_LIMIT;
    }
    void *new_buf = alloc->alloc(alloc->ctx, new_bytes);
    if (new_buf == NULL) {
        return IKB_ERR_NOMEM;
    }
    if (*inout_ptr != NULL && *inout_cap > 0u) {
        size_t old_bytes = (size_t)(*inout_cap) * elem_size;
        memcpy(new_buf, *inout_ptr, old_bytes);
        alloc->free(alloc->ctx, *inout_ptr);
    }
    *inout_ptr = new_buf;
    *inout_cap = new_cap;
    return IKB_OK;
}

static ikb_err_t push_layout_item(rd_layout_t *L, const rd_item_t *it) {
    ikb_err_t err = grow_array(&L->alloc, (void **)&L->items, &L->item_cap,
                               L->item_count + 1u, sizeof(rd_item_t));
    if (err != IKB_OK) {
        return err;
    }
    L->items[L->item_count++] = *it;
    return IKB_OK;
}

static ikb_err_t push_page_start(rd_layout_t *L, uint32_t start_item) {
    ikb_err_t err = grow_array(&L->alloc, (void **)&L->page_starts, &L->page_cap,
                               L->page_count + 2u, sizeof(uint32_t));
    if (err != IKB_OK) {
        return err;
    }
    L->page_starts[L->page_count++] = start_item;
    return IKB_OK;
}

/* -------------------------------------------------------------------------
 * Vertical pagination with heading keep-with-next & FULL_PAGE breaks
 * ------------------------------------------------------------------------- */
static ikb_err_t start_next_page(rd_build_ctx_t *B, uint32_t first_item_idx) {
    rd_layout_t *L = B->layout;
    ikb_err_t err = push_page_start(L, first_item_idx);
    if (err != IKB_OK) {
        return err;
    }
    B->cur_page_start_item  = first_item_idx;
    B->cur_y                = B->content_top;
    B->page_has_items       = false;
    B->page_has_non_heading = false;
    B->prev_was_heading     = false;
    B->prev_was_code        = false;
    return IKB_OK;
}

static ikb_err_t place_vertical_item(rd_build_ctx_t *B, rd_item_t it, int32_t gap_before) {
    rd_layout_t *L = B->layout;
    bool is_heading = (it.heading_level > 0u);
    bool is_full_page = (it.kind == (uint8_t)RD_ITEM_BLOCK_IMAGE)
                     && ((it.flags & RD_ITEM_FLAG_FULL_PAGE) != 0u);

    if (is_full_page) {
        /* §8.3(2)#8: FULL_PAGE forces page break before & after, ignores margins */
        if (B->pending_heading_keep && B->page_has_non_heading && !B->heading_pushed_once) {
            /* Push trailing heading before FULL_PAGE? Keep heading on its own page before full-page image */
            B->pending_heading_keep = false;
        }
        if (B->page_has_items) {
            ikb_err_t err = start_next_page(B, L->item_count);
            if (err != IKB_OK) {
                return err;
            }
        }
        it.x = (int16_t)(((int32_t)L->cfg.viewport_w - (int32_t)it.w) / 2);
        it.y = (int16_t)(((int32_t)L->cfg.viewport_h - (int32_t)it.h) / 2);
        ikb_err_t err = push_layout_item(L, &it);
        if (err != IKB_OK) {
            return err;
        }
        B->page_has_items       = true;
        B->page_has_non_heading = true;
        /* Force next item onto a fresh page */
        B->cur_y                = B->content_bottom + 1;
        B->pending_heading_keep = false;
        return IKB_OK;
    }

    /* Force fresh page if previous item was FULL_PAGE */
    if (B->page_has_items && B->cur_y > B->content_bottom) {
        ikb_err_t err = start_next_page(B, L->item_count);
        if (err != IKB_OK) {
            return err;
        }
    }

    int32_t eff_gap = B->page_has_items ? gap_before : 0;
    int32_t next_y  = B->cur_y + eff_gap;

    if (B->page_has_items && (next_y + (int32_t)it.h > B->content_bottom)) {
        /* Overflow on current page! Check heading keep-with-next (§8.3(2)#3):
         * Push trailing heading group once when current page already has prior
         * non-heading content before keep_heading_first_item. */
        if (B->pending_heading_keep
            && B->page_has_non_heading
            && !B->heading_pushed_once
            && B->keep_heading_first_item > B->cur_page_start_item
            && B->keep_heading_first_item < L->item_count) {
            uint32_t push_idx = B->keep_heading_first_item;
            int32_t delta_y = B->content_top - (int32_t)L->items[push_idx].y;
            for (uint32_t k = push_idx; k < L->item_count; k++) {
                L->items[k].y = (int16_t)((int32_t)L->items[k].y + delta_y);
            }
            ikb_err_t err = push_page_start(L, push_idx);
            if (err != IKB_OK) {
                return err;
            }
            const rd_item_t *last_h = &L->items[L->item_count - 1u];
            B->cur_page_start_item  = push_idx;
            B->cur_y                = (int32_t)last_h->y + (int32_t)last_h->h;
            B->page_has_items       = true;
            B->page_has_non_heading = false;
            B->prev_was_heading     = true;
            B->heading_pushed_once  = true;

            eff_gap = gap_before;
            next_y  = B->cur_y + eff_gap;
            if (next_y + (int32_t)it.h > B->content_bottom) {
                /* Follow-up item is itself oversized (e.g. tall block image); start another page */
                err = start_next_page(B, L->item_count);
                if (err != IKB_OK) {
                    return err;
                }
                next_y = B->cur_y;
            }
        } else {
            ikb_err_t err = start_next_page(B, L->item_count);
            if (err != IKB_OK) {
                return err;
            }
            next_y = B->cur_y;
        }
    }

    it.y = (int16_t)next_y;
    uint32_t placed_idx = L->item_count;
    ikb_err_t err = push_layout_item(L, &it);
    if (err != IKB_OK) {
        return err;
    }

    B->cur_y          = next_y + (int32_t)it.h;
    B->page_has_items = true;

    if (is_heading) {
        if (!B->pending_heading_keep) {
            B->pending_heading_keep    = true;
            B->heading_pushed_once     = false;
            B->keep_heading_first_item = placed_idx;
        }
        B->prev_was_heading = true;
    } else {
        B->pending_heading_keep = false;
        B->heading_pushed_once  = false;
        B->page_has_non_heading = true;
        B->prev_was_heading     = false;
    }
    B->prev_was_code = ((it.flags & RD_ITEM_FLAG_CODE_BLOCK) != 0u);
    return IKB_OK;
}

/* -------------------------------------------------------------------------
 * Block span & paragraph inspection helpers
 * ------------------------------------------------------------------------- */
typedef struct {
    bool    is_hr;
    bool    is_code;
    uint8_t heading_level;
    uint8_t quote_depth;
    uint8_t align;
} rd_para_style_t;

static void inspect_para_block_spans(const ikc_chapter_view_t *view,
                                     const rd_layout_cfg_t *cfg,
                                     uint32_t p_start, uint32_t p_end,
                                     rd_para_style_t *out_ps) {
    memset(out_ps, 0, sizeof(*out_ps));
    uint32_t best_align_len = UINT32_MAX;
    uint8_t  explicit_align = (uint8_t)IKB_ALIGN_DEFAULT;

    for (uint32_t i = 0u; i < view->span_count; i++) {
        ikb_span_t sp;
        if (ikc_view_span(view, i, &sp) != IKB_OK) {
            break;
        }
        if (sp.text_offset > p_start) {
            break;
        }
        if (sp.kind == (uint8_t)IKB_SPAN_HR) {
            if (p_start == p_end && sp.text_offset == p_start && sp.length == 0u) {
                out_ps->is_hr = true;
            }
            continue;
        }
        if (sp.kind < 1u || sp.kind > 4u || sp.length == 0u) {
            continue;
        }
        uint32_t sp_end = sp.text_offset + sp.length;
        if (!(sp.text_offset <= p_start && p_end <= sp_end && p_start < sp_end)) {
            continue;
        }
        if (sp.kind == (uint8_t)IKB_SPAN_HEADING && sp.arg >= 1u && sp.arg <= 6u) {
            out_ps->heading_level = sp.arg;
        } else if (sp.kind == (uint8_t)IKB_SPAN_CODE_BLOCK) {
            out_ps->is_code = true;
        } else if (sp.kind == (uint8_t)IKB_SPAN_QUOTE) {
            /* §8.3(2)#4: depth = max(active QUOTE.arg), never summed */
            if (sp.arg > out_ps->quote_depth) {
                out_ps->quote_depth = sp.arg;
            }
        } else if (sp.kind == (uint8_t)IKB_SPAN_ALIGN && sp.arg <= (uint8_t)IKB_ALIGN_RIGHT) {
            /* §4.3(1) rule 4: innermost ALIGN (minimum length) wins */
            if (sp.length <= best_align_len) {
                best_align_len = sp.length;
                explicit_align = sp.arg;
            }
        }
    }

    if (explicit_align != (uint8_t)IKB_ALIGN_DEFAULT) {
        out_ps->align = explicit_align;
    } else if (out_ps->heading_level == 1u && !cfg->h1_align_left) {
        out_ps->align = (uint8_t)IKB_ALIGN_CENTER;
    } else {
        out_ps->align = (uint8_t)IKB_ALIGN_LEFT;
    }
}

/* §4.5 rule 9 & §8.3(2)#1: check if range has any visible non-ignorable content */
static bool range_is_visually_empty(const ikc_chapter_view_t *view,
                                    const rd_layout_cfg_t *cfg,
                                    uint32_t start, uint32_t end) {
    if (cfg->footnote_style < (uint8_t)RD_FOOTNOTE_HIDDEN) {
        uint16_t fn_i = rd_lower_bound_footnote(view, start);
        if (fn_i < view->footnote_count) {
            ikb_footnote_t fn;
            if (ikc_view_footnote(view, fn_i, &fn, NULL) == IKB_OK && fn.text_offset <= end) {
                return false;
            }
        }
    }

    const uint8_t *text = (const uint8_t *)view->text;
    uint32_t pos = start;
    while (pos < end) {
        uint32_t cp = 0u;
        size_t adv = rd_utf8_decode_one(text + pos, (size_t)(end - pos), &cp);
        if (adv == 0u) {
            break;
        }
        if (rd_is_default_ignorable(cp) || cp == 0x00ADu) {
            pos += (uint32_t)adv;
            continue;
        }
        return false;
    }
    return true;
}

/* §8.3(2)#1 & §4.5 rule 9: detect leading U+3000 or two ASCII spaces, skipping default-ignorables */
static bool starts_with_source_indent(const uint8_t *text, uint32_t start, uint32_t end) {
    uint32_t pos = start;
    uint32_t first_cp = 0u;
    bool got_first = false;

    while (pos < end) {
        uint32_t cp = 0u;
        size_t adv = rd_utf8_decode_one(text + pos, (size_t)(end - pos), &cp);
        if (adv == 0u) {
            break;
        }
        pos += (uint32_t)adv;
        if (rd_is_default_ignorable(cp) || cp == 0x00ADu) {
            continue;
        }
        if (!got_first) {
            first_cp  = cp;
            got_first = true;
            if (first_cp == 0x3000u) {
                return true;
            }
            if (first_cp != 0x0020u) {
                return false;
            }
        } else {
            return (cp == 0x0020u);
        }
    }
    return false;
}

static bool peek_next_seg_scalar(const uint8_t *text, uint32_t pos, uint32_t seg_end,
                                 uint32_t *out_cp) {
    uint32_t cur = pos;
    while (cur < seg_end) {
        uint32_t cp = 0u;
        size_t adv = rd_utf8_decode_one(text + cur, (size_t)(seg_end - cur), &cp);
        if (adv == 0u) {
            return false;
        }
        if (rd_is_default_ignorable(cp) || cp == 0x00ADu) {
            cur += (uint32_t)adv;
            continue;
        }
        if (cp == 0xFFFCu) {
            return false;
        }
        *out_cp = cp;
        return true;
    }
    return false;
}

/* -------------------------------------------------------------------------
 * Tokenize a hard line segment [seg_start, seg_end) (no '\n', no U+2028,
 * no block-level U+FFFC) and annotate legal line-break opportunities.
 * ------------------------------------------------------------------------- */
static bool tokenize_footnotes_at(rd_build_ctx_t *B,
                                    uint32_t para_start, uint32_t pos,
                                    uint32_t first_span_idx, uint8_t base_flags,
                                    const rd_para_style_t *ps, const rd_face_t *base_face,
                                    bool allow_fn_here, uint16_t *inout_fn_cursor,
                                    rd_tok_t *out) {
    rd_layout_t *L = B->layout;
    const ikc_chapter_view_t *view = L->view;

    bool found = false;
    while (*inout_fn_cursor < view->footnote_count) {
        ikb_footnote_t fn;
        if (ikc_view_footnote(view, *inout_fn_cursor, &fn, NULL) != IKB_OK || fn.text_offset > pos) {
            break;
        }
        uint16_t fn_idx = (*inout_fn_cursor)++;
        if (fn.text_offset < pos || !allow_fn_here) {
            continue;
        }
        uint32_t mcps[10];
        uint8_t n_mcps = rd_format_footnote_marker(fn_idx, L->cfg.footnote_style, mcps);
        if (n_mcps == 0u) {
            continue;
        }
        uint32_t style_pos = (pos > para_start) ? (pos - 1u) : pos;
        uint8_t inherited = rd_inline_style_at(view, first_span_idx, style_pos, base_flags);
        inherited = (uint8_t)(inherited & (uint8_t)~(RD_STYLE_SUB | RD_STYLE_UNDERLINE | RD_STYLE_STRIKE));
        uint8_t fn_flags = (uint8_t)(inherited | (uint8_t)RD_STYLE_SUP);
        const rd_face_t *fn_face = rd_resolve_face(B->font, L->cfg.base_size_px,
                                                   fn_flags, ps->heading_level, base_face);
        int32_t total_fn_adv = 0;
        for (uint8_t k = 0u; k < n_mcps; k++) {
            int16_t ca = (fn_face != NULL && fn_face->measure_advance != NULL)
                       ? fn_face->measure_advance(fn_face->ctx, mcps[k])
                       : (int16_t)(L->normal_em_width / 2);
            if (k > 0u && !ps->is_code && L->cfg.letter_gap != 0) {
                total_fn_adv += (int32_t)L->cfg.letter_gap;
            }
            total_fn_adv += (int32_t)ca;
        }
        if (total_fn_adv < 0) {
            total_fn_adv = 0;
        }
        if (found) {
            total_fn_adv += out->adv_w;
            if (!ps->is_code) total_fn_adv += L->cfg.letter_gap;
        } else {
            out->text_off  = pos;
            out->cp        = mcps[0];
            out->byte_len  = 0u;
            out->tok_kind  = (uint8_t)RD_TOK_FOOTNOTE;
            out->unit_kind = (uint8_t)RD_UNIT_PUNCT;
            out->flags     = RD_TOK_FLAG_NO_START;
            found = true;
        }
        out->adv_w = (int16_t)((total_fn_adv > 32767) ? 32767 : total_fn_adv);
    }
    return found;
}

static bool tokenize_inline_image_at(rd_build_ctx_t *B, uint32_t pos,
                                       const rd_face_t *face,
                                       uint16_t *inout_img_cursor, rd_tok_t *out) {
    rd_layout_t *L = B->layout;
    const ikc_chapter_view_t *view = L->view;

    while (*inout_img_cursor < view->image_count) {
        ikb_image_info_t img;
        if (ikc_view_image(view, *inout_img_cursor, &img, NULL) != IKB_OK) {
            break;
        }
        if (img.text_offset >= pos) {
            if (img.text_offset == pos && (img.flags & IKB_IMG_FLAG_IS_INLINE) != 0u) {
                uint16_t dw = 0u;
                uint16_t dh = 0u;
                bool is_alt = false;
                bool hidden = false;
                rd_calc_inline_image_box(&L->cfg, face, &img, &dw, &dh, &is_alt, &hidden);
                (*inout_img_cursor)++;
                if (!hidden && dw > 0u) {
                    out->text_off  = pos;
                    out->cp        = 0xFFFCu;
                    out->adv_w     = (int16_t)dw;
                    out->byte_len  = 3u;
                    out->tok_kind  = (uint8_t)RD_TOK_IMAGE;
                    out->unit_kind = (uint8_t)RD_UNIT_IMAGE;
                    out->flags     = 0u;
                    return true;
                }
            }
            break;
        }
        (*inout_img_cursor)++;
    }
    return false;
}

typedef struct {
    rd_build_ctx_t        *build;
    const rd_para_style_t *style;
    const rd_face_t       *base_face;
    uint32_t               start, end;
    uint32_t               first_span;
    uint8_t                base_flags;
    bool                   include_start_fn, include_end_fn;
} rd_segment_t;

static bool next_token(const rd_segment_t *seg, rd_cursor_t *cursor, rd_tok_t *tok) {
    rd_build_ctx_t *B = seg->build;
    rd_layout_t *L = B->layout;
    const ikc_chapter_view_t *view = L->view;
    const uint8_t *text = (const uint8_t *)view->text;
    const rd_para_style_t *ps = seg->style;
    const uint32_t seg_end = seg->end;

    while (true) {
        uint32_t pos = cursor->pos;
        if (cursor->fn_cursor < view->footnote_count) {
            bool allow = (pos == seg->start) ? seg->include_start_fn
                                             : (pos != seg_end || seg->include_end_fn);
            if (tokenize_footnotes_at(B, B->para.start, pos, seg->first_span,
                                      seg->base_flags, ps, seg->base_face, allow,
                                      &cursor->fn_cursor, tok)) {
                return true;
            }
        }
        if (pos >= seg_end) return false;
        uint32_t cp = 0u;
        size_t adv_bytes = rd_utf8_decode_one(text + pos, (size_t)(seg_end - pos), &cp);
        if (adv_bytes == 0u) return false;
        cursor->pos += (uint32_t)adv_bytes;
        if (rd_is_default_ignorable(cp)) continue;

        uint8_t style_flags = rd_inline_style_at(view, seg->first_span, pos, seg->base_flags);
        const rd_face_t *face = rd_resolve_face(B->font, L->cfg.base_size_px,
                                                style_flags, ps->heading_level, seg->base_face);
        if (cp == 0xFFFCu) {
            cursor->prev_scalar = 0u;
            if (tokenize_inline_image_at(B, pos, face, &cursor->img_cursor, tok)) return true;
            continue;
        }

        tok->text_off = pos;
        tok->cp = cp;
        tok->byte_len = (uint8_t)adv_bytes;
        if (cp == 0x00ADu) {
            tok->adv_w = (face != NULL && face->measure_advance != NULL)
                       ? face->measure_advance(face->ctx, 0x002Du)
                       : (int16_t)(L->normal_em_width / 2);
            tok->tok_kind = (uint8_t)RD_TOK_SOFT_HYPHEN;
            tok->unit_kind = (uint8_t)RD_UNIT_PUNCT;
            tok->flags = RD_TOK_FLAG_NO_START;
            return true;
        }

        uint32_t prev_scalar = cursor->prev_scalar;
        bool has_prev_scalar = prev_scalar != 0u;
        cursor->prev_scalar = cp;
        if (cp == 0x0009u) {
            int16_t sp_w = (face != NULL && face->measure_advance != NULL)
                         ? face->measure_advance(face->ctx, 0x0020u)
                         : (int16_t)(L->normal_em_width / 2);
            if (sp_w <= 0) sp_w = 8;
            tok->adv_w = (int16_t)(sp_w * 4);
            tok->tok_kind = (uint8_t)RD_TOK_TAB;
            tok->unit_kind = (uint8_t)RD_UNIT_TAB;
            tok->flags = 0u;
            return true;
        }

        uint32_t next_scalar = 0u;
        bool has_next_scalar = rd_word_needs_lookahead(cp)
                            && peek_next_seg_scalar(text, cursor->pos, seg_end, &next_scalar);

        uint8_t ukind = (uint8_t)RD_UNIT_PUNCT;
        if (cp == 0x0020u) {
            ukind = (uint8_t)RD_UNIT_SPACE;
        } else if (rd_is_word_char_ctx(cp, prev_scalar, has_prev_scalar, next_scalar, has_next_scalar)) {
            ukind = (uint8_t)RD_UNIT_WORD;
        } else if (rd_is_cjk_char(cp)) {
            ukind = (uint8_t)RD_UNIT_CJK;
        }

        uint8_t tflags = 0u;
        if (!ps->is_code && ukind != (uint8_t)RD_UNIT_WORD && ukind != (uint8_t)RD_UNIT_SPACE) {
            if (rd_is_kinsoku_no_start_ctx(cp, prev_scalar, has_prev_scalar)) {
                tflags = (uint8_t)(tflags | RD_TOK_FLAG_NO_START | RD_TOK_FLAG_HANGABLE);
            }
            if (rd_is_kinsoku_no_end_ctx(cp, prev_scalar, has_prev_scalar)) {
                tflags = (uint8_t)(tflags | RD_TOK_FLAG_NO_END);
            }
        }

        int16_t adv = (face != NULL && face->measure_advance != NULL)
                    ? face->measure_advance(face->ctx, cp)
                    : L->normal_em_width;
        tok->adv_w = adv;
        tok->tok_kind = (uint8_t)RD_TOK_CHAR;
        tok->unit_kind = ukind;
        tok->flags = tflags;
        return true;
    }
}

/* Resolve a whole run of spaces once; every potential break in the run
 * depends on whether the following non-space may start a line. */
static bool after_spaces_allowed(const rd_segment_t *seg, rd_cursor_t probe) {
    rd_tok_t t;
    while (next_token(seg, &probe, &t)) {
        if (t.unit_kind != RD_UNIT_SPACE) return (t.flags & RD_TOK_FLAG_NO_START) == 0u;
    }
    return false;
}

static bool can_break_after(bool code, uint32_t prev_cp, const rd_tok_t *cur,
                            const rd_tok_t *next, bool space_run_ok) {
    if (next == NULL) return true;
    if (next->tok_kind == RD_TOK_FOOTNOTE) return false;
    if (code) return true;
    if (cur->tok_kind == RD_TOK_SOFT_HYPHEN) return (next->flags & RD_TOK_FLAG_NO_START) == 0u;
    if (next->tok_kind == RD_TOK_SOFT_HYPHEN) return false;
    if (next->unit_kind == RD_UNIT_SPACE) return space_run_ok;
    if ((next->flags & RD_TOK_FLAG_NO_START) != 0u) return false;
    if (cur->unit_kind == RD_UNIT_SPACE) return true;
    if ((cur->flags & RD_TOK_FLAG_NO_END) != 0u || rd_is_indivisible_pair(cur->cp, next->cp)) {
        return false;
    }
    if (cur->unit_kind == RD_UNIT_WORD
        && (next->unit_kind == RD_UNIT_WORD || next->cp == 0x002Du || next->cp == 0x2010u)) {
        return false;
    }
    if ((cur->cp == 0x002Du || cur->cp == 0x2010u) && next->unit_kind == RD_UNIT_WORD) {
        return rd_is_word_letter(prev_cp) && rd_is_word_letter(next->cp);
    }
    return true;
}

/* Advance in pixels, before justification. A soft hyphen is measured only
 * as a possible line ending; the unbroken run keeps its previous width. */
static int64_t advance_token(const rd_segment_t *seg, const rd_tok_t *tk,
                             uint8_t prev, int64_t dx) {
    const rd_layout_t *L = seg->build->layout;
    if (tk->tok_kind == RD_TOK_TAB) {
        int32_t tab_px = (tk->adv_w > 0) ? tk->adv_w : 32;
        return ((dx / tab_px) + 1) * tab_px;
    }
    if (prev != RD_UNIT_NONE && prev != RD_UNIT_TAB && !seg->style->is_code) {
        dx += L->cfg.letter_gap;
        if (dx < 0) dx = 0;
        if ((prev == RD_UNIT_CJK && tk->unit_kind == RD_UNIT_WORD)
            || (prev == RD_UNIT_WORD && tk->unit_kind == RD_UNIT_CJK)) {
            dx += L->eff_cjk_latin_gap;
        }
    }
    return dx + ((tk->adv_w > 0) ? tk->adv_w : 0);
}

static void set_line_end(rd_item_t *item, const rd_tok_t *end, bool is_code, uint32_t min_end) {
    uint32_t off = end->text_off + end->byte_len;
    if (off < min_end) off = min_end;
    item->text_len = (!is_code && end->unit_kind == RD_UNIT_SPACE) ? 0u : off - item->text_offset;
    item->flags &= (uint8_t)~(RD_ITEM_FLAG_INC_END_FN | RD_ITEM_FLAG_SOFT_HYPHEN);
    if (item->text_len > 0u && end->tok_kind == RD_TOK_FOOTNOTE) {
        item->flags |= RD_ITEM_FLAG_INC_END_FN;
    }
    if (end->tok_kind == RD_TOK_SOFT_HYPHEN) item->flags |= RD_ITEM_FLAG_SOFT_HYPHEN;
}

/* Keep just the best fit and the preceding legal boundary. The cursor
 * contains all context necessary to replay a word that overflowed. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline)) /* Keep the scan and pagination frames separate on small stacks. */
#endif
static bool break_line(const rd_segment_t *seg, rd_cursor_t *cursor, rd_line_t *line,
                       int16_t avail_w, int32_t hang_px, bool first_line) {
    const bool code = seg->style->is_code;
    rd_cursor_t after = *cursor;
    rd_tok_t cur;
    for (;;) {
        if (!next_token(seg, &after, &cur)) return false;
        if (code || first_line || cur.unit_kind != RD_UNIT_SPACE) break;
        after.prev_token_cp = cur.cp;
    }

    memset(line, 0, sizeof(*line));
    line->avail_w = avail_w;
    line->item.kind = RD_ITEM_TEXT_LINE;
    line->item.quote_depth = seg->style->quote_depth;
    line->item.heading_level = seg->style->heading_level;
    line->item.text_offset = cur.text_off;
    if (code) line->item.flags |= RD_ITEM_FLAG_CODE_BLOCK;
    if (cur.tok_kind == RD_TOK_FOOTNOTE) line->item.flags |= RD_ITEM_FLAG_INC_START_FN;

    bool first = true;
    bool have_break = false;
    bool at_end = false;
    bool space_run_ok = !code && cur.unit_kind == RD_UNIT_SPACE && after_spaces_allowed(seg, after);
    uint8_t prev_unit = RD_UNIT_NONE;
    int64_t dx = 0;
    uint32_t cjk = 0u; /* 0, 1, or 2 for any line ineligible for the orphan rule */
    rd_tok_t end = cur;
    rd_break_t legal = {0};
    rd_break_t chosen = {0};
    for (;;) {
        uint32_t prev_cp = after.prev_token_cp;
        after.prev_token_cp = cur.cp;
        rd_cursor_t after_next = after;
        rd_tok_t next;
        bool more = next_token(seg, &after_next, &next);
        if (!code && more && next.unit_kind == RD_UNIT_SPACE && cur.unit_kind != RD_UNIT_SPACE) {
            space_run_ok = after_spaces_allowed(seg, after_next);
        }
        bool legal_here = can_break_after(code, prev_cp, &cur, more ? &next : NULL, space_run_ok);
        bool shy = cur.tok_kind == RD_TOK_SOFT_HYPHEN;
        bool space = !code && cur.unit_kind == RD_UNIT_SPACE;
        int64_t next_dx = advance_token(seg, &cur, prev_unit, dx);
        int32_t limit = avail_w;
        if (legal_here && (cur.flags & RD_TOK_FLAG_HANGABLE) != 0u) limit += hang_px;

        if (!shy && !space && next_dx > limit) {
            if (first) {
                /* Make progress even if a single glyph is wider than the viewport. */
                chosen.after = after;
                chosen.end = cur;
                at_end = !more;
                if (more && next.tok_kind == RD_TOK_FOOTNOTE) {
                    after_next.prev_token_cp = next.cp;
                    chosen.after = after_next;
                    chosen.end = next;
                    if (code) at_end = !next_token(seg, &after_next, &next);
                }
                line->lone_cjk = cur.unit_kind == RD_UNIT_CJK;
            }
            break;
        }
        if (!space) end = cur;
        if (cur.unit_kind == RD_UNIT_WORD || cur.tok_kind == RD_TOK_IMAGE) cjk = 2u;
        else if (cur.unit_kind == RD_UNIT_CJK && cjk < 2u) cjk++;

        bool fits_break = legal_here && (!shy || next_dx <= avail_w);
        if (fits_break || first || (!have_break && !shy && next_dx <= avail_w)) {
            chosen.after = after;
            chosen.end = end;
            line->earlier = legal;
            line->lone_cjk = cjk == 1u;
            if (fits_break) have_break = true;
            at_end = !more;
        }
        if (legal_here) {
            legal.after = after;
            legal.end = end;
        }
        if (!shy) {
            dx = next_dx;
            prev_unit = cur.unit_kind;
        }
        if (!more) break;
        after = after_next;
        cur = next;
        first = false;
    }
    /* Code lines retain even trailing default-ignorable scalars. */
    set_line_end(&line->item, &chosen.end, code, code && at_end ? seg->end : 0u);
    *cursor = chosen.after;
    return true;
}

static void finalize_text_item(rd_build_ctx_t *B,
                               rd_item_t *it,
                               int16_t line_x0,
                               int16_t line_avail_w,
                               const rd_para_style_t *ps,
                               bool allow_justify) {
    rd_layout_t *L = B->layout;
    it->x        = line_x0;
    it->flags    = (uint8_t)(it->flags & (uint8_t)~RD_ITEM_FLAG_JUSTIFY);
    it->extra_px = 0;

    rd_line_metrics_t m;
    if (rd_shape_line_ex(L, it, B->font, &B->para, NULL, NULL, &m) != IKB_OK) {
        it->h = L->normal_line_height;
        it->w = 0;
        return;
    }
    it->h = (m.line_h > 0) ? m.line_h : L->normal_line_height;

    int32_t slack = (int32_t)line_avail_w - (int32_t)m.total_w;
    if (allow_justify
        && L->cfg.justify
        && !ps->is_code
        && ps->heading_level == 0u
        && ps->align == (uint8_t)IKB_ALIGN_LEFT
        && slack > 0
        && (int64_t)slack * 100 <= (int64_t)line_avail_w * 35
        && (m.space_count > 0u || m.cjk_gap_count > 0u)) {
        it->flags    = (uint8_t)(it->flags | RD_ITEM_FLAG_JUSTIFY);
        it->extra_px = (int16_t)slack;
        rd_line_metrics_t jm;
        if (rd_shape_line_ex(L, it, B->font, &B->para, NULL, NULL, &jm) == IKB_OK) {
            it->w = jm.total_w;
        } else {
            it->w = line_avail_w;
        }
        return;
    }

    it->w = m.total_w;
    if (ps->align == (uint8_t)IKB_ALIGN_CENTER && slack > 0) {
        it->x = (int16_t)((int32_t)line_x0 + slack / 2);
    } else if (ps->align == (uint8_t)IKB_ALIGN_RIGHT && slack > 0) {
        it->x = (int16_t)((int32_t)line_x0 + slack);
    }
}

/* Only the last two lines can be changed by the orphan rule. Re-measure
 * the candidate using the same shaper as the final lines. */
static void rebalance_last_lines(const rd_segment_t *seg, rd_line_t *prev,
                                 rd_line_t *last, int32_t hang_px) {
    const rd_break_t *br = &prev->earlier;
    if (br->end.tok_kind == 0u || (br->end.flags & RD_TOK_FLAG_NO_END) != 0u) {
        return;
    }
    rd_build_ctx_t *B = seg->build;
    rd_item_t left = prev->item;
    set_line_end(&left, &br->end, false, 0u);
    rd_line_metrics_t m;
    if (rd_shape_line_ex(B->layout, &left, B->font, &B->para, NULL, NULL, &m) != IKB_OK) return;
    int32_t slack = (int32_t)prev->avail_w - m.total_w;
    if (slack < 0 || slack * 100 > (int32_t)prev->avail_w * 35) return;

    rd_cursor_t cursor = br->after;
    rd_tok_t first;
    do {
        if (!next_token(seg, &cursor, &first)) return;
    } while (first.unit_kind == RD_UNIT_SPACE);
    rd_item_t right = last->item;
    if (first.text_off > right.text_offset) return;
    right.text_len += right.text_offset - first.text_off;
    right.text_offset = first.text_off;
    right.flags &= (uint8_t)~RD_ITEM_FLAG_INC_START_FN;
    if (first.tok_kind == RD_TOK_FOOTNOTE) right.flags |= RD_ITEM_FLAG_INC_START_FN;
    if (rd_shape_line_ex(B->layout, &right, B->font, &B->para, NULL, NULL, &m) != IKB_OK
        || m.total_w > (int32_t)last->avail_w + hang_px) return;
    prev->item = left;
    last->item = right;
}

static ikb_err_t place_line(const rd_segment_t *seg, rd_line_t *line,
                             int32_t gap, bool justify) {
    finalize_text_item(seg->build, &line->item, line->item.x, line->avail_w,
                       seg->style, justify);
    return place_vertical_item(seg->build, line->item, gap);
}

static ikb_err_t layout_hard_segment(rd_build_ctx_t *B,
                                     uint32_t seg_start, uint32_t seg_end,
                                     const rd_para_style_t *ps,
                                     int16_t block_x0, int16_t block_avail_w,
                                     int16_t first_line_indent,
                                     int32_t first_line_gap_before,
                                     bool is_para_first_seg,
                                     bool is_soft_break_end,
                                     bool inc_start_fn,
                                     bool inc_end_fn) {
    rd_layout_t *L = B->layout;
    uint8_t flags = RD_STYLE_NORMAL;
    if (ps->heading_level > 0u) flags = RD_STYLE_HEADING | RD_STYLE_BOLD;
    else if (ps->is_code) flags = RD_STYLE_CODE;
    rd_segment_t seg = {
        .build = B, .style = ps, .start = seg_start, .end = seg_end,
        .first_span = rd_lower_bound_span(L->view, B->para.start),
        .include_start_fn = inc_start_fn, .include_end_fn = inc_end_fn,
        .base_flags = flags,
        .base_face = rd_resolve_face(B->font, L->cfg.base_size_px, flags, ps->heading_level,
                                     B->normal_face)
    };
    rd_cursor_t cursor = {
        .pos = seg_start,
        .fn_cursor = rd_lower_bound_footnote(L->view, seg_start),
        .img_cursor = rd_lower_bound_image(L->view, seg_start)
    };

    int32_t hang_px = ((int32_t)L->normal_em_width * 35) / 100;
    if (!L->cfg.hang_punct || ps->is_code || L->cfg.margin_right < hang_px) hang_px = 0;

    rd_line_t *pending = &B->lines[0];
    rd_line_t *current = &B->lines[1];
    int32_t gap = first_line_gap_before;
    bool first = true;
    for (;;) {
        int16_t indent = (first && first_line_indent > 0 && first_line_indent < block_avail_w)
                       ? first_line_indent : 0;
        int16_t avail = (int16_t)(block_avail_w - indent);
        if (avail < 1) avail = 1;
        if (!break_line(&seg, &cursor, current, avail, hang_px, first)) break;
        current->item.x = (int16_t)(block_x0 + indent);
        if (first && is_para_first_seg) current->item.flags |= RD_ITEM_FLAG_PARA_START;

        if (!first) {
            /* A trailing run of spaces doesn't produce another line. */
            if (L->cfg.avoid_lone_last_char && !ps->is_code && ps->heading_level == 0u
                && !is_soft_break_end && current->lone_cjk) {
                rd_cursor_t look = cursor;
                rd_tok_t t;
                bool more;
                do {
                    more = next_token(&seg, &look, &t);
                } while (more && t.unit_kind == RD_UNIT_SPACE);
                if (!more) rebalance_last_lines(&seg, pending, current, hang_px);
            }
            ikb_err_t err = place_line(&seg, pending, gap, true);
            if (err != IKB_OK) return err;
            gap = L->eff_line_gap;
        }
        rd_line_t *tmp = pending;
        pending = current;
        current = tmp;
        first = false;
    }
    if (!first) return place_line(&seg, pending, gap, false);

    /* Explicit empty segment, e.g. between two U+2028 soft line breaks. */
    rd_item_t blank = {0};
    blank.text_offset = seg_start;
    blank.x = block_x0;
    blank.h = L->normal_line_height;
    blank.kind = RD_ITEM_TEXT_LINE;
    blank.flags = ps->is_code ? RD_ITEM_FLAG_CODE_BLOCK : 0u;
    blank.quote_depth = ps->quote_depth;
    blank.heading_level = ps->heading_level;
    return place_vertical_item(B, blank, first_line_gap_before);
}

static int32_t compute_block_gap_before(const rd_build_ctx_t *B,
                                        const rd_para_style_t *ps,
                                        bool suppress_para_gap) {
    const rd_layout_t *L = B->layout;
    if (suppress_para_gap || (ps->is_code && B->prev_was_code)) {
        return (int32_t)L->eff_line_gap;
    }
    int32_t pg = (int32_t)L->eff_para_gap;
    if (B->prev_was_heading) {
        /* §8.3(2)#3: heading has para_gap * 0.8 after */
        return (int32_t)L->eff_line_gap + (pg * 8 + 5) / 10;
    }
    if (ps->heading_level > 0u) {
        /* §8.3(2)#3: heading has para_gap * 1.2 before */
        return (int32_t)L->eff_line_gap + (pg * 12 + 5) / 10;
    }
    return (int32_t)L->eff_line_gap + pg;
}

/* Lay out a text sub-paragraph [sub_start, sub_end), splitting on U+2028 */
static ikb_err_t layout_text_subpara(rd_build_ctx_t *B,
                                     uint32_t sub_start, uint32_t sub_end,
                                     const rd_para_style_t *ps,
                                     int16_t block_x0, int16_t block_avail_w,
                                     bool is_para_first_sub,
                                     bool suppress_para_gap,
                                     bool inc_start_fn,
                                     bool inc_end_fn) {
    rd_layout_t *L = B->layout;
    const uint8_t *text = (const uint8_t *)L->view->text;

    uint32_t seg_start = sub_start;
    bool first_hard_seg = true;

    while (true) {
        /* Scan for U+2028 (0xE2 0x80 0xA8) */
        uint32_t pos = seg_start;
        bool found_2028 = false;
        while (pos + 3u <= sub_end) {
            if (text[pos] == 0xE2u && text[pos + 1u] == 0x80u && text[pos + 2u] == 0xA8u) {
                found_2028 = true;
                break;
            }
            pos++;
        }
        uint32_t seg_end = found_2028 ? pos : sub_end;

        int16_t indent = 0;
        if (first_hard_seg
            && is_para_first_sub
            && !ps->is_code
            && ps->heading_level == 0u
            && ps->align == (uint8_t)IKB_ALIGN_LEFT
            && L->cfg.indent_em > 0u
            && !starts_with_source_indent(text, seg_start, seg_end)) {
            indent = (int16_t)((int32_t)L->cfg.indent_em * (int32_t)L->normal_em_width);
        }

        int32_t gap_before = first_hard_seg
                           ? compute_block_gap_before(B, ps, suppress_para_gap)
                           : (int32_t)L->eff_line_gap;

        bool seg_inc_start = first_hard_seg ? inc_start_fn : true;
        bool seg_inc_end   = found_2028 ? true : inc_end_fn;

        ikb_err_t err = layout_hard_segment(B, seg_start, seg_end, ps,
                                            block_x0, block_avail_w, indent,
                                            gap_before,
                                            first_hard_seg && is_para_first_sub,
                                            found_2028,
                                            seg_inc_start, seg_inc_end);
        if (err != IKB_OK) {
            return err;
        }

        if (!found_2028) {
            break;
        }
        seg_start      = pos + 3u;
        first_hard_seg = false;
    }
    return IKB_OK;
}

static ikb_err_t layout_one_paragraph(rd_build_ctx_t *B, uint32_t p_start, uint32_t p_end) {
    rd_layout_t *L = B->layout;
    const ikc_chapter_view_t *view = L->view;

    B->para = (rd_para_bounds_t){ p_start, p_end };
    rd_para_style_t ps;
    inspect_para_block_spans(view, &L->cfg, p_start, p_end, &ps);

    int32_t content_w = (int32_t)L->cfg.viewport_w
                      - (int32_t)L->cfg.margin_left
                      - (int32_t)L->cfg.margin_right;
    int32_t q_indent = (int32_t)ps.quote_depth * (int32_t)L->normal_em_width;
    if (q_indent > content_w - (int32_t)L->normal_em_width) {
        q_indent = (content_w > (int32_t)L->normal_em_width)
                 ? (content_w - (int32_t)L->normal_em_width)
                 : 0;
    }
    int16_t block_x0      = (int16_t)((int32_t)L->cfg.margin_left + q_indent);
    int16_t block_avail_w = (int16_t)(content_w - q_indent);

    /* 1. Horizontal rule (IKB_SPAN_HR on empty paragraph) */
    if (ps.is_hr) {
        rd_item_t hr;
        memset(&hr, 0, sizeof(hr));
        int16_t hr_w = (int16_t)(((int32_t)block_avail_w * 40) / 100);
        if (hr_w < 1) hr_w = 1;
        hr.text_offset = p_start;
        hr.text_len    = 0u;
        hr.x           = (int16_t)(block_x0 + (block_avail_w - hr_w) / 2);
        hr.w           = hr_w;
        hr.h           = (int16_t)((L->normal_line_height > 4) ? (L->normal_line_height / 2) : 4);
        hr.kind        = (uint8_t)RD_ITEM_HR;
        hr.quote_depth = ps.quote_depth;
        return place_vertical_item(B, hr, compute_block_gap_before(B, &ps, false));
    }

    /* 2. Visually empty paragraph (includes default-ignorable-only paragraphs per §4.5 rule 9) */
    if (range_is_visually_empty(view, &L->cfg, p_start, p_end)) {
        if ((view->flags & IKC_FLAG_TEXT_VERBATIM) != 0u) {
            /* §4.5 rule 2 & §8.3(2)#1: 0-height and no extra para_gap under TEXT_VERBATIM */
            return IKB_OK;
        }
        rd_item_t ep;
        memset(&ep, 0, sizeof(ep));
        ep.text_offset = p_start;
        ep.text_len    = p_end - p_start;
        ep.x           = block_x0;
        ep.w           = 0;
        ep.h           = L->normal_line_height;
        ep.kind        = (uint8_t)RD_ITEM_EMPTY_PARA;
        ep.flags       = ps.is_code ? RD_ITEM_FLAG_CODE_BLOCK : 0u;
        ep.quote_depth = ps.quote_depth;
        return place_vertical_item(B, ep, compute_block_gap_before(B, &ps, false));
    }

    /* 3. Scan for any block-level U+FFFC images inside [p_start, p_end) */
    uint16_t img_i = rd_lower_bound_image(view, p_start);
    uint32_t sub_start = p_start;
    bool had_prior_in_para = false;

    while (img_i < view->image_count) {
        ikb_image_info_t img;
        if (ikc_view_image(view, img_i, &img, NULL) != IKB_OK || img.text_offset >= p_end) {
            break;
        }
        uint16_t cur_img_idx = img_i++;
        if ((img.flags & IKB_IMG_FLAG_IS_INLINE) != 0u) {
            continue;
        }

        /* Block image at img.text_offset: emit preceding text sub-paragraph if non-empty */
        if (img.text_offset > sub_start && !range_is_visually_empty(view, &L->cfg, sub_start, img.text_offset)) {
            ikb_err_t err = layout_text_subpara(B, sub_start, img.text_offset, &ps,
                                                block_x0, block_avail_w,
                                                !had_prior_in_para, had_prior_in_para,
                                                true, true);
            if (err != IKB_OK) {
                return err;
            }
            had_prior_in_para = true;
        }

        uint16_t dw = 0u;
        uint16_t dh = 0u;
        bool is_alt = false;
        bool full_page = false;
        bool hidden = false;
        rd_calc_block_image_box(&L->cfg, L->eff_max_image_h, block_avail_w,
                                L->normal_em_width, L->normal_line_height,
                                &img, &dw, &dh, &is_alt, &full_page, &hidden);
        if (!hidden && dw > 0u && dh > 0u) {
            rd_item_t bit;
            memset(&bit, 0, sizeof(bit));
            bit.text_offset = img.text_offset;
            bit.text_len    = 3u;
            bit.x           = (int16_t)((int32_t)block_x0 + ((int32_t)block_avail_w - (int32_t)dw) / 2);
            bit.w           = (int16_t)dw;
            bit.h           = (int16_t)dh;
            bit.image_index = cur_img_idx;
            bit.kind        = (uint8_t)RD_ITEM_BLOCK_IMAGE;
            bit.quote_depth = ps.quote_depth;
            if (is_alt) {
                bit.flags = (uint8_t)(bit.flags | RD_ITEM_FLAG_ALT_BOX);
            }
            if (full_page) {
                bit.flags = (uint8_t)(bit.flags | RD_ITEM_FLAG_FULL_PAGE);
            }
            int32_t img_gap = compute_block_gap_before(B, &ps, had_prior_in_para);
            ikb_err_t err = place_vertical_item(B, bit, img_gap);
            if (err != IKB_OK) {
                return err;
            }
        }
        had_prior_in_para = true;
        sub_start = img.text_offset + 3u;
    }

    /* Emit remaining text after last block image (or entire paragraph if no block image) */
    if (sub_start < p_end || !had_prior_in_para) {
        if (!had_prior_in_para || !range_is_visually_empty(view, &L->cfg, sub_start, p_end)) {
            ikb_err_t err = layout_text_subpara(B, sub_start, p_end, &ps,
                                                block_x0, block_avail_w,
                                                !had_prior_in_para, had_prior_in_para,
                                                !had_prior_in_para, true);
            if (err != IKB_OK) {
                return err;
            }
        }
    }
    return IKB_OK;
}

/* -------------------------------------------------------------------------
 * Public rd_layout API
 * ------------------------------------------------------------------------- */
ikb_err_t rd_layout_build(rd_layout_t *out_layout,
                          const ikc_chapter_view_t *view,
                          const rd_font_t *font,
                          const rd_layout_cfg_t *cfg,
                          const ikb_alloc_t *alloc) {
    if (out_layout == NULL || view == NULL || font == NULL || font->resolve == NULL
        || cfg == NULL || alloc == NULL || alloc->alloc == NULL || alloc->free == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    memset(out_layout, 0, sizeof(*out_layout));

    int32_t content_w = (int32_t)cfg->viewport_w - (int32_t)cfg->margin_left - (int32_t)cfg->margin_right;
    int32_t content_h = (int32_t)cfg->viewport_h - (int32_t)cfg->margin_top - (int32_t)cfg->margin_bottom;
    if (content_w <= 0 || content_h <= 0 || cfg->base_size_px == 0u) {
        return IKB_ERR_INVALID_ARG;
    }

    const rd_face_t *normal_face = rd_resolve_face(font, cfg->base_size_px,
                                                   (uint8_t)RD_STYLE_NORMAL, 0u, NULL);
    if (normal_face == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (normal_face->prewarm != NULL && view->text != NULL && view->text_size > 0u) {
        (void)normal_face->prewarm(normal_face->ctx, view->text, (size_t)view->text_size);
    }

    int16_t n_lh  = (normal_face->line_height > 0) ? normal_face->line_height : (int16_t)cfg->base_size_px;
    int16_t n_em  = (normal_face->em_width > 0) ? normal_face->em_width : (int16_t)cfg->base_size_px;
    int16_t n_asc = (normal_face->ascent > 0) ? normal_face->ascent : (int16_t)(((int32_t)n_lh * 80) / 100);

    out_layout->view               = view;
    out_layout->cfg                = *cfg;
    out_layout->alloc              = *alloc;
    out_layout->normal_line_height = n_lh;
    out_layout->normal_em_width    = n_em;
    out_layout->normal_ascent      = n_asc;
    out_layout->eff_line_gap       = (cfg->line_gap < 0)
                                   ? (int16_t)(((int32_t)n_lh * 35 + 50) / 100)
                                   : cfg->line_gap;
    out_layout->eff_para_gap       = (cfg->para_gap < 0)
                                   ? (int16_t)(((int32_t)n_lh * 60 + 50) / 100)
                                   : cfg->para_gap;
    out_layout->eff_cjk_latin_gap  = (cfg->cjk_latin_gap < 0)
                                   ? (int16_t)(n_em / 5)
                                   : cfg->cjk_latin_gap;

    uint32_t auto_img_h = ((uint32_t)content_h * 65u + 50u) / 100u;
    if (auto_img_h == 0u) auto_img_h = 1u;
    uint32_t max_img_h = (cfg->max_image_h == 0u) ? auto_img_h : (uint32_t)cfg->max_image_h;
    if (max_img_h > (uint32_t)content_h) {
        max_img_h = (uint32_t)content_h;
    }
    out_layout->eff_max_image_h = (uint16_t)max_img_h;

    rd_build_ctx_t B;
    memset(&B, 0, sizeof(B));
    B.layout         = out_layout;
    B.font           = font;
    B.normal_face    = normal_face;
    B.content_top    = (int32_t)cfg->margin_top;
    B.content_bottom = (int32_t)cfg->viewport_h - (int32_t)cfg->margin_bottom;

    ikb_err_t err = start_next_page(&B, 0u);
    if (err != IKB_OK) {
        rd_layout_free(out_layout);
        return err;
    }

    const uint8_t *text = (const uint8_t *)view->text;
    const uint32_t text_len = view->text_size;

    if (text_len == 0u) {
        if (view->span_count > 0u || view->footnote_count > 0u) {
            err = layout_one_paragraph(&B, 0u, 0u);
        }
    } else {
        uint32_t p_start = 0u;
        while (err == IKB_OK) {
            uint32_t p_end = p_start;
            while (p_end < text_len && text[p_end] != (uint8_t)'\n') {
                p_end++;
            }
            err = layout_one_paragraph(&B, p_start, p_end);
            if (p_end >= text_len) {
                break;
            }
            p_start = p_end + 1u;
        }
    }

    if (err != IKB_OK) {
        rd_layout_free(out_layout);
        return err;
    }

    /* Sentinel entry at page_starts[page_count] = item_count */
    out_layout->page_starts[out_layout->page_count] = out_layout->item_count;
    return IKB_OK;
}

void rd_layout_free(rd_layout_t *layout) {
    if (layout == NULL) {
        return;
    }
    if (layout->items != NULL && layout->alloc.free != NULL) {
        layout->alloc.free(layout->alloc.ctx, layout->items);
    }
    if (layout->page_starts != NULL && layout->alloc.free != NULL) {
        layout->alloc.free(layout->alloc.ctx, layout->page_starts);
    }
    memset(layout, 0, sizeof(*layout));
}

uint32_t rd_layout_page_count(const rd_layout_t *layout) {
    return (layout != NULL) ? layout->page_count : 0u;
}

uint32_t rd_layout_page_offset(const rd_layout_t *layout, uint32_t page_index) {
    if (layout == NULL || page_index >= layout->page_count || layout->page_starts == NULL) {
        return 0u;
    }
    uint32_t i0 = layout->page_starts[page_index];
    uint32_t i1 = layout->page_starts[page_index + 1u];
    if (i0 < i1 && i0 < layout->item_count) {
        return layout->items[i0].text_offset;
    }
    return 0u;
}

uint32_t rd_layout_page_end_offset(const rd_layout_t *layout, uint32_t page_index) {
    if (layout == NULL || page_index >= layout->page_count || layout->page_starts == NULL) {
        return 0u;
    }
    if (page_index + 1u < layout->page_count) {
        return rd_layout_page_offset(layout, page_index + 1u);
    }
    return (layout->view != NULL) ? layout->view->text_size : 0u;
}

bool rd_layout_page_has_images(const rd_layout_t *layout, uint32_t page_index) {
    if (layout == NULL || layout->view == NULL || page_index >= layout->page_count) {
        return false;
    }
    if (layout->cfg.image_mode == (uint8_t)RD_IMAGE_HIDDEN
        || layout->cfg.image_mode == (uint8_t)RD_IMAGE_ALT_ONLY) {
        return false;
    }

    uint32_t i0 = layout->page_starts[page_index];
    uint32_t i1 = layout->page_starts[page_index + 1u];
    for (uint32_t i = i0; i < i1; i++) {
        const rd_item_t *it = &layout->items[i];
        if (it->kind == (uint8_t)RD_ITEM_BLOCK_IMAGE) {
            if ((it->flags & RD_ITEM_FLAG_ALT_BOX) == 0u) {
                return true;
            }
        } else if (it->kind == (uint8_t)RD_ITEM_TEXT_LINE && it->text_len >= 3u) {
            uint16_t img_i = rd_lower_bound_image(layout->view, it->text_offset);
            while (img_i < layout->view->image_count) {
                ikb_image_info_t img;
                if (ikc_view_image(layout->view, img_i, &img, NULL) != IKB_OK) {
                    break;
                }
                if (img.text_offset >= it->text_offset + it->text_len) {
                    break;
                }
                if ((img.flags & IKB_IMG_FLAG_IS_INLINE) != 0u
                    && img.pixel_fmt != (uint8_t)IKB_PIX_NONE) {
                    return true;
                }
                img_i++;
            }
        }
    }
    return false;
}

uint32_t rd_layout_page_at(const rd_layout_t *layout, uint32_t utf8_offset) {
    if (layout == NULL || layout->page_count <= 1u) {
        return 0u;
    }
    uint32_t lo = 0u;
    uint32_t hi = layout->page_count;
    while (lo + 1u < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        uint32_t mid_off = rd_layout_page_offset(layout, mid);
        if (mid_off <= utf8_offset) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return lo;
}

ikb_err_t rd_layout_page_items(const rd_layout_t *layout, uint32_t page_index,
                               const rd_item_t **out_items, uint32_t *out_count) {
    if (layout == NULL || out_items == NULL || out_count == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (page_index >= layout->page_count) {
        return IKB_ERR_NOT_FOUND;
    }
    uint32_t i0 = layout->page_starts[page_index];
    uint32_t i1 = layout->page_starts[page_index + 1u];
    *out_items = (i0 < i1) ? &layout->items[i0] : NULL;
    *out_count = i1 - i0;
    return IKB_OK;
}

uint16_t rd_layout_page_footnotes(const rd_layout_t *layout, uint32_t page_index,
                                  rd_page_footnote_t *out_notes, uint16_t max_notes) {
    if (layout == NULL || layout->view == NULL || page_index >= layout->page_count) {
        return 0u;
    }
    const ikc_chapter_view_t *view = layout->view;
    if (view->footnote_count == 0u) {
        return 0u;
    }

    uint32_t i0 = layout->page_starts[page_index];
    uint32_t i1 = layout->page_starts[page_index + 1u];
    if (i0 >= i1) {
        return 0u;
    }

    uint16_t found = 0u;
    uint16_t fn_cursor = rd_lower_bound_footnote(view, layout->items[i0].text_offset);

    for (uint32_t i = i0; i < i1 && fn_cursor < view->footnote_count; i++) {
        const rd_item_t *it = &layout->items[i];
        if (it->kind != (uint8_t)RD_ITEM_TEXT_LINE) {
            continue;
        }
        uint32_t start = it->text_offset;
        uint32_t end   = start + it->text_len;
        bool inc_start = (it->flags & RD_ITEM_FLAG_INC_START_FN) != 0u;
        bool inc_end   = (it->flags & RD_ITEM_FLAG_INC_END_FN) != 0u;

        while (fn_cursor < view->footnote_count) {
            ikb_footnote_t fn;
            const char *fn_text = NULL;
            if (ikc_view_footnote(view, fn_cursor, &fn, &fn_text) != IKB_OK) {
                break;
            }
            if (fn.text_offset > end) {
                break;
            }
            if (fn.text_offset == end && end > start && !inc_end) {
                break; /* Belongs to start of next item */
            }
            if (fn.text_offset < start || (fn.text_offset == start && !inc_start)) {
                fn_cursor++;
                continue;
            }

            if (out_notes != NULL && found < max_notes) {
                out_notes[found].footnote_index = fn_cursor;
                out_notes[found].text_offset    = fn.text_offset;
                out_notes[found].text           = fn_text;
                out_notes[found].text_len       = fn.str_len;
            }
            found++;
            fn_cursor++;
        }
    }
    return found;
}
