#include "rd_internal.h"

/* -------------------------------------------------------------------------
 * Tokenized inline segment representation (heap-allocated working buffer;
 * keeps every stack frame < 384 B under -Wframe-larger-than=512).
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
#define RD_TOK_FLAG_CAN_BREAK_AFTER (1u << 2)
#define RD_TOK_FLAG_HANGABLE        (1u << 3)

typedef struct {
    uint32_t text_off;
    uint32_t cp;
    int16_t  adv_w;
    uint8_t  byte_len;
    uint8_t  tok_kind;
    uint8_t  unit_kind;
    uint8_t  flags;
} rd_tok_t;

typedef struct {
    rd_layout_t     *layout;
    const rd_font_t *font;
    const rd_face_t *normal_face;
    rd_tok_t        *toks;
    uint32_t         tok_count;
    uint32_t         tok_cap;
    rd_item_t       *seg_lines;
    uint32_t         seg_line_count;
    uint32_t         seg_line_cap;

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

static ikb_err_t push_tok(rd_build_ctx_t *B, const rd_tok_t *t) {
    ikb_err_t err = grow_array(&B->layout->alloc, (void **)&B->toks, &B->tok_cap,
                               B->tok_count + 1u, sizeof(rd_tok_t));
    if (err != IKB_OK) {
        return err;
    }
    B->toks[B->tok_count++] = *t;
    return IKB_OK;
}

static ikb_err_t push_seg_line(rd_build_ctx_t *B, const rd_item_t *it) {
    ikb_err_t err = grow_array(&B->layout->alloc, (void **)&B->seg_lines, &B->seg_line_cap,
                               B->seg_line_count + 1u, sizeof(rd_item_t));
    if (err != IKB_OK) {
        return err;
    }
    B->seg_lines[B->seg_line_count++] = *it;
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
static ikb_err_t tokenize_footnotes_at(rd_build_ctx_t *B,
                                       uint32_t para_start, uint32_t pos,
                                       uint32_t first_span_idx, uint8_t base_flags,
                                       const rd_para_style_t *ps, const rd_face_t *base_face,
                                       bool allow_fn_here, uint16_t *inout_fn_cursor) {
    rd_layout_t *L = B->layout;
    const ikc_chapter_view_t *view = L->view;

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
        if (B->tok_count > 0u
            && B->toks[B->tok_count - 1u].tok_kind == (uint8_t)RD_TOK_FOOTNOTE
            && B->toks[B->tok_count - 1u].text_off == pos) {
            int32_t merged = (int32_t)B->toks[B->tok_count - 1u].adv_w + total_fn_adv;
            if (!ps->is_code && L->cfg.letter_gap != 0) {
                merged += (int32_t)L->cfg.letter_gap;
            }
            B->toks[B->tok_count - 1u].adv_w = (int16_t)((merged > 32767) ? 32767 : merged);
        } else {
            rd_tok_t ft;
            ft.text_off  = pos;
            ft.cp        = mcps[0];
            ft.adv_w     = (int16_t)((total_fn_adv > 32767) ? 32767 : total_fn_adv);
            ft.byte_len  = 0u;
            ft.tok_kind  = (uint8_t)RD_TOK_FOOTNOTE;
            ft.unit_kind = (uint8_t)RD_UNIT_PUNCT;
            ft.flags     = RD_TOK_FLAG_NO_START;
            ikb_err_t err = push_tok(B, &ft);
            if (err != IKB_OK) {
                return err;
            }
        }
    }
    return IKB_OK;
}

static ikb_err_t tokenize_inline_image_at(rd_build_ctx_t *B, uint32_t pos,
                                          const rd_face_t *face,
                                          uint16_t *inout_img_cursor) {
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
                    rd_tok_t itok;
                    itok.text_off  = pos;
                    itok.cp        = 0xFFFCu;
                    itok.adv_w     = (int16_t)dw;
                    itok.byte_len  = 3u;
                    itok.tok_kind  = (uint8_t)RD_TOK_IMAGE;
                    itok.unit_kind = (uint8_t)RD_UNIT_IMAGE;
                    itok.flags     = 0u;
                    return push_tok(B, &itok);
                }
            }
            break;
        }
        (*inout_img_cursor)++;
    }
    return IKB_OK;
}

static void annotate_token_breaks(rd_build_ctx_t *B, bool is_code) {
    for (uint32_t i = 0u; i + 1u < B->tok_count; i++) {
        rd_tok_t *cur = &B->toks[i];
        const rd_tok_t *nxt = &B->toks[i + 1u];

        if (nxt->tok_kind == (uint8_t)RD_TOK_FOOTNOTE) {
            continue;
        }
        if (is_code) {
            cur->flags = (uint8_t)(cur->flags | RD_TOK_FLAG_CAN_BREAK_AFTER);
            continue;
        }
        if (cur->tok_kind == (uint8_t)RD_TOK_SOFT_HYPHEN) {
            if ((nxt->flags & RD_TOK_FLAG_NO_START) == 0u) {
                cur->flags = (uint8_t)(cur->flags | RD_TOK_FLAG_CAN_BREAK_AFTER);
            }
            continue;
        }
        if (nxt->tok_kind == (uint8_t)RD_TOK_SOFT_HYPHEN) {
            continue;
        }
        if (cur->unit_kind == (uint8_t)RD_UNIT_SPACE || nxt->unit_kind == (uint8_t)RD_UNIT_SPACE) {
            uint32_t k = i + 1u;
            while (k < B->tok_count && B->toks[k].unit_kind == (uint8_t)RD_UNIT_SPACE) {
                k++;
            }
            if (k < B->tok_count && (B->toks[k].flags & RD_TOK_FLAG_NO_START) == 0u) {
                cur->flags = (uint8_t)(cur->flags | RD_TOK_FLAG_CAN_BREAK_AFTER);
            }
            continue;
        }
        if ((cur->flags & RD_TOK_FLAG_NO_END) != 0u || (nxt->flags & RD_TOK_FLAG_NO_START) != 0u) {
            continue;
        }
        if (rd_is_indivisible_pair(cur->cp, nxt->cp)) {
            continue;
        }
        if (cur->unit_kind == (uint8_t)RD_UNIT_WORD && nxt->unit_kind == (uint8_t)RD_UNIT_WORD) {
            continue;
        }
        if (cur->unit_kind == (uint8_t)RD_UNIT_WORD && (nxt->cp == 0x002Du || nxt->cp == 0x2010u)) {
            continue;
        }
        if (cur->cp == 0x002Du || cur->cp == 0x2010u) {
            bool prev_let = (i > 0u) && rd_is_word_letter(B->toks[i - 1u].cp);
            bool next_let = rd_is_word_letter(nxt->cp);
            if (!(prev_let && next_let) && nxt->unit_kind == (uint8_t)RD_UNIT_WORD) {
                continue;
            }
        }
        cur->flags = (uint8_t)(cur->flags | RD_TOK_FLAG_CAN_BREAK_AFTER);
    }
    if (B->tok_count > 0u) {
        B->toks[B->tok_count - 1u].flags = (uint8_t)(B->toks[B->tok_count - 1u].flags | RD_TOK_FLAG_CAN_BREAK_AFTER);
    }
}

static ikb_err_t tokenize_hard_segment(rd_build_ctx_t *B,
                                       uint32_t para_start,
                                       uint32_t seg_start, uint32_t seg_end,
                                       const rd_para_style_t *ps,
                                       bool include_start_fn,
                                       bool include_end_fn) {
    rd_layout_t *L = B->layout;
    const ikc_chapter_view_t *view = L->view;
    const uint8_t *text = (const uint8_t *)view->text;

    B->tok_count = 0u;

    uint8_t base_flags = (uint8_t)RD_STYLE_NORMAL;
    if (ps->heading_level > 0u) {
        base_flags = (uint8_t)((uint8_t)RD_STYLE_HEADING | (uint8_t)RD_STYLE_BOLD);
    } else if (ps->is_code) {
        base_flags = (uint8_t)RD_STYLE_CODE;
    }
    const rd_face_t *base_face = rd_resolve_face(B->font, L->cfg.base_size_px,
                                                 base_flags, ps->heading_level, B->normal_face);
    uint32_t first_span_idx = rd_lower_bound_span(view, para_start);
    uint16_t fn_cursor      = rd_lower_bound_footnote(view, seg_start);
    uint16_t img_cursor     = rd_lower_bound_image(view, seg_start);

    uint32_t prev_scalar = 0u;
    bool has_prev_scalar = false;
    rd_tok_t tok;

    uint32_t pos = seg_start;
    while (true) {
        bool allow_fn_here = (pos > seg_start && pos < seg_end)
                          || (pos == seg_start && include_start_fn)
                          || (pos == seg_end && (seg_end > seg_start ? include_end_fn : include_start_fn));

        ikb_err_t err = tokenize_footnotes_at(B, para_start, pos, first_span_idx,
                                              base_flags, ps, base_face,
                                              allow_fn_here, &fn_cursor);
        if (err != IKB_OK) {
            return err;
        }
        if (pos >= seg_end) {
            break;
        }

        uint32_t cp = 0u;
        size_t adv_bytes = rd_utf8_decode_one(text + pos, (size_t)(seg_end - pos), &cp);
        if (adv_bytes == 0u) {
            break;
        }
        uint32_t next_pos = pos + (uint32_t)adv_bytes;

        if (rd_is_default_ignorable(cp)) {
            pos = next_pos;
            continue;
        }

        uint8_t style_flags = rd_inline_style_at(view, first_span_idx, pos, base_flags);
        const rd_face_t *face = rd_resolve_face(B->font, L->cfg.base_size_px,
                                                style_flags, ps->heading_level, base_face);

        if (cp == 0x00ADu) {
            int16_t hy_adv = (face != NULL && face->measure_advance != NULL)
                           ? face->measure_advance(face->ctx, 0x002Du)
                           : (int16_t)(L->normal_em_width / 2);
            tok.text_off  = pos;
            tok.cp        = cp;
            tok.adv_w     = hy_adv;
            tok.byte_len  = (uint8_t)adv_bytes;
            tok.tok_kind  = (uint8_t)RD_TOK_SOFT_HYPHEN;
            tok.unit_kind = (uint8_t)RD_UNIT_PUNCT;
            tok.flags     = RD_TOK_FLAG_NO_START;
            err = push_tok(B, &tok);
            if (err != IKB_OK) {
                return err;
            }
            pos = next_pos;
            continue;
        }

        if (cp == 0x0009u) {
            int16_t sp_w = (face != NULL && face->measure_advance != NULL)
                         ? face->measure_advance(face->ctx, 0x0020u)
                         : (int16_t)(L->normal_em_width / 2);
            if (sp_w <= 0) sp_w = 8;
            tok.text_off  = pos;
            tok.cp        = cp;
            tok.adv_w     = (int16_t)(sp_w * 4);
            tok.byte_len  = (uint8_t)adv_bytes;
            tok.tok_kind  = (uint8_t)RD_TOK_TAB;
            tok.unit_kind = (uint8_t)RD_UNIT_TAB;
            tok.flags     = 0u;
            err = push_tok(B, &tok);
            if (err != IKB_OK) {
                return err;
            }
            prev_scalar     = cp;
            has_prev_scalar = true;
            pos             = next_pos;
            continue;
        }

        if (cp == 0xFFFCu) {
            err = tokenize_inline_image_at(B, pos, face, &img_cursor);
            if (err != IKB_OK) {
                return err;
            }
            has_prev_scalar = false;
            pos = next_pos;
            continue;
        }

        uint32_t next_scalar = 0u;
        bool has_next_scalar = peek_next_seg_scalar(text, next_pos, seg_end, &next_scalar);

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
        tok.text_off  = pos;
        tok.cp        = cp;
        tok.adv_w     = adv;
        tok.byte_len  = (uint8_t)adv_bytes;
        tok.tok_kind  = (uint8_t)RD_TOK_CHAR;
        tok.unit_kind = ukind;
        tok.flags     = tflags;
        err = push_tok(B, &tok);
        if (err != IKB_OK) {
            return err;
        }

        prev_scalar     = cp;
        has_prev_scalar = true;
        pos             = next_pos;
    }

    annotate_token_breaks(B, ps->is_code);
    return IKB_OK;
}

/* Measure token slice [t0 .. t1] (inclusive) matching shape_step_unit() 1-to-1 */
static int32_t measure_token_slice(const rd_build_ctx_t *B,
                                   uint32_t t0, uint32_t t1,
                                   bool is_code, bool *out_ends_with_shy) {
    const rd_layout_t *L = B->layout;
    int32_t cur_dx = 0;
    uint8_t prev_unit = (uint8_t)RD_UNIT_NONE;
    bool has_prev = false;

    /* Trim trailing spaces in non-code mode */
    uint32_t eff_end = t1;
    if (!is_code) {
        while (eff_end > t0 && B->toks[eff_end].unit_kind == (uint8_t)RD_UNIT_SPACE) {
            eff_end--;
        }
        if (eff_end == t0 && B->toks[t0].unit_kind == (uint8_t)RD_UNIT_SPACE) {
            if (out_ends_with_shy != NULL) {
                *out_ends_with_shy = false;
            }
            return 0;
        }
    }

    bool ends_shy = (B->toks[eff_end].tok_kind == (uint8_t)RD_TOK_SOFT_HYPHEN);
    if (out_ends_with_shy != NULL) {
        *out_ends_with_shy = ends_shy;
    }

    for (uint32_t i = t0; i <= eff_end; i++) {
        const rd_tok_t *tk = &B->toks[i];
        if (tk->tok_kind == (uint8_t)RD_TOK_SOFT_HYPHEN && i < eff_end) {
            continue;
        }
        if (tk->tok_kind == (uint8_t)RD_TOK_TAB) {
            int32_t tab_px = (tk->adv_w > 0) ? (int32_t)tk->adv_w : 32;
            cur_dx    = ((cur_dx / tab_px) + 1) * tab_px;
            has_prev  = true;
            prev_unit = (uint8_t)RD_UNIT_TAB;
            continue;
        }
        if (has_prev && prev_unit != (uint8_t)RD_UNIT_TAB) {
            if (!is_code && L->cfg.letter_gap != 0) {
                cur_dx += (int32_t)L->cfg.letter_gap;
                if (cur_dx < 0) cur_dx = 0;
            }
            if (!is_code && L->eff_cjk_latin_gap > 0) {
                bool cw = (prev_unit == (uint8_t)RD_UNIT_CJK && tk->unit_kind == (uint8_t)RD_UNIT_WORD)
                       || (prev_unit == (uint8_t)RD_UNIT_WORD && tk->unit_kind == (uint8_t)RD_UNIT_CJK);
                if (cw) {
                    cur_dx += (int32_t)L->eff_cjk_latin_gap;
                }
            }
        }
        cur_dx   += (tk->adv_w > 0) ? (int32_t)tk->adv_w : 0;
        has_prev  = true;
        prev_unit = tk->unit_kind;
    }
    return cur_dx;
}

static void build_item_from_tok_range(const rd_build_ctx_t *B,
                                      uint32_t t0, uint32_t t1,
                                      uint32_t seg_end_off,
                                      int16_t line_x0,
                                      const rd_para_style_t *ps,
                                      bool is_para_start_line,
                                      rd_item_t *out_it) {
    memset(out_it, 0, sizeof(*out_it));
    out_it->kind          = (uint8_t)RD_ITEM_TEXT_LINE;
    out_it->x             = line_x0;
    out_it->quote_depth   = ps->quote_depth;
    out_it->heading_level = ps->heading_level;

    uint8_t flags = 0u;
    if (ps->is_code) {
        flags = (uint8_t)(flags | RD_ITEM_FLAG_CODE_BLOCK);
    }
    if (is_para_start_line) {
        flags = (uint8_t)(flags | RD_ITEM_FLAG_PARA_START);
    }

    uint32_t eff_end = t1;
    if (!ps->is_code) {
        while (eff_end > t0 && B->toks[eff_end].unit_kind == (uint8_t)RD_UNIT_SPACE) {
            eff_end--;
        }
    }

    if (!ps->is_code && eff_end == t0 && B->toks[t0].unit_kind == (uint8_t)RD_UNIT_SPACE) {
        out_it->text_offset = B->toks[t0].text_off;
        out_it->text_len    = 0u;
        out_it->flags       = flags;
        return;
    }

    uint32_t start_off = B->toks[t0].text_off;
    uint32_t end_off   = B->toks[eff_end].text_off + (uint32_t)B->toks[eff_end].byte_len;
    if (eff_end + 1u == B->tok_count && t1 + 1u == B->tok_count && ps->is_code) {
        end_off = seg_end_off;
    }

    if (B->toks[t0].tok_kind == (uint8_t)RD_TOK_FOOTNOTE) {
        flags = (uint8_t)(flags | RD_ITEM_FLAG_INC_START_FN);
    }
    if (end_off > start_off && B->toks[eff_end].tok_kind == (uint8_t)RD_TOK_FOOTNOTE) {
        flags = (uint8_t)(flags | RD_ITEM_FLAG_INC_END_FN);
    }
    if (B->toks[eff_end].tok_kind == (uint8_t)RD_TOK_SOFT_HYPHEN) {
        flags = (uint8_t)(flags | RD_ITEM_FLAG_SOFT_HYPHEN);
    }

    out_it->text_offset = start_off;
    out_it->text_len    = end_off - start_off;
    out_it->flags       = flags;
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
    if (rd_shape_line_ex(L, it, B->font, NULL, NULL, &m) != IKB_OK) {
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
        if (rd_shape_line_ex(L, it, B->font, NULL, NULL, &jm) == IKB_OK) {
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

/* -------------------------------------------------------------------------
 * Break a hard segment into lines, apply avoid_lone_last_char with 3 guards,
 * and place finalized lines onto pages.
 * ------------------------------------------------------------------------- */
typedef struct {
    uint32_t t0;
    uint32_t t1;
    int16_t  x0;
    int16_t  avail_w;
    bool     is_first;
} rd_line_span_t;

static bool is_lone_last_cjk_slice(const rd_build_ctx_t *B, uint32_t t0, uint32_t t1) {
    uint32_t cjk_count = 0u;
    for (uint32_t i = t0; i <= t1; i++) {
        const rd_tok_t *tk = &B->toks[i];
        if (tk->tok_kind == (uint8_t)RD_TOK_IMAGE) {
            return false;
        }
        if (tk->unit_kind == (uint8_t)RD_UNIT_WORD) {
            return false;
        }
        if (tk->unit_kind == (uint8_t)RD_UNIT_CJK) {
            cjk_count++;
            if (cjk_count > 1u) {
                return false;
            }
        }
    }
    return (cjk_count == 1u);
}

static ikb_err_t layout_hard_segment(rd_build_ctx_t *B,
                                     uint32_t para_start,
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

    ikb_err_t err = tokenize_hard_segment(B, para_start, seg_start, seg_end, ps, inc_start_fn, inc_end_fn);
    if (err != IKB_OK) {
        return err;
    }

    if (B->tok_count == 0u) {
        /* Explicit empty segment (e.g. between two U+2028 soft line breaks) */
        rd_item_t blank;
        memset(&blank, 0, sizeof(blank));
        blank.text_offset   = seg_start;
        blank.text_len      = 0u;
        blank.x             = block_x0;
        blank.w             = 0;
        blank.h             = L->normal_line_height;
        blank.kind          = (uint8_t)RD_ITEM_TEXT_LINE;
        blank.flags         = ps->is_code ? RD_ITEM_FLAG_CODE_BLOCK : 0u;
        blank.quote_depth   = ps->quote_depth;
        blank.heading_level = ps->heading_level;
        return place_vertical_item(B, blank, first_line_gap_before);
    }

    int32_t hang_px = 0;
    int32_t hang_max = ((int32_t)L->normal_em_width * 35) / 100;
    if (L->cfg.hang_punct && !ps->is_code && (int32_t)L->cfg.margin_right >= hang_max) {
        hang_px = hang_max;
    }

    B->seg_line_count = 0u;
    rd_line_span_t prev_span = { 0u, 0u, 0, 0, false };
    rd_line_span_t last_span = { 0u, 0u, 0, 0, false };

    uint32_t cursor = 0u;
    bool first_line = true;

    while (cursor < B->tok_count) {
        if (!ps->is_code && !first_line) {
            while (cursor < B->tok_count && B->toks[cursor].unit_kind == (uint8_t)RD_UNIT_SPACE) {
                cursor++;
            }
            if (cursor >= B->tok_count) {
                break;
            }
        }

        int16_t indent = (first_line && first_line_indent > 0 && first_line_indent < block_avail_w)
                       ? first_line_indent
                       : 0;
        int16_t lx0 = (int16_t)(block_x0 + indent);
        int16_t lav = (int16_t)(block_avail_w - indent);
        if (lav < 1) {
            lav = 1;
        }

        /* Incremental scan matching measure_token_slice() */
        int32_t cur_dx = 0;
        uint8_t prev_unit = (uint8_t)RD_UNIT_NONE;
        bool has_prev = false;

        bool have_break = false;
        uint32_t best_t1 = cursor;
        uint32_t fallback_t1 = cursor;

        for (uint32_t i = cursor; i < B->tok_count; i++) {
            const rd_tok_t *tk = &B->toks[i];

            if (tk->tok_kind == (uint8_t)RD_TOK_SOFT_HYPHEN) {
                if ((tk->flags & RD_TOK_FLAG_CAN_BREAK_AFTER) != 0u) {
                    int32_t shy_dx = cur_dx;
                    if (has_prev && prev_unit != (uint8_t)RD_UNIT_TAB && !ps->is_code && L->cfg.letter_gap != 0) {
                        shy_dx += (int32_t)L->cfg.letter_gap;
                        if (shy_dx < 0) shy_dx = 0;
                    }
                    shy_dx += (tk->adv_w > 0) ? (int32_t)tk->adv_w : 0;
                    if (shy_dx <= (int32_t)lav) {
                        have_break = true;
                        best_t1    = i;
                    }
                }
                continue;
            }

            int32_t next_dx = cur_dx;
            if (tk->tok_kind == (uint8_t)RD_TOK_TAB) {
                int32_t tab_px = (tk->adv_w > 0) ? (int32_t)tk->adv_w : 32;
                next_dx = ((next_dx / tab_px) + 1) * tab_px;
            } else {
                if (has_prev && prev_unit != (uint8_t)RD_UNIT_TAB) {
                    if (!ps->is_code && L->cfg.letter_gap != 0) {
                        next_dx += (int32_t)L->cfg.letter_gap;
                        if (next_dx < 0) next_dx = 0;
                    }
                    if (!ps->is_code && L->eff_cjk_latin_gap > 0) {
                        bool cw = (prev_unit == (uint8_t)RD_UNIT_CJK && tk->unit_kind == (uint8_t)RD_UNIT_WORD)
                               || (prev_unit == (uint8_t)RD_UNIT_WORD && tk->unit_kind == (uint8_t)RD_UNIT_CJK);
                        if (cw) {
                            next_dx += (int32_t)L->eff_cjk_latin_gap;
                        }
                    }
                }
                next_dx += (tk->adv_w > 0) ? (int32_t)tk->adv_w : 0;
            }

            /* Trailing space does not count towards line overflow in non-code mode */
            bool is_ignorable_space = (!ps->is_code && tk->unit_kind == (uint8_t)RD_UNIT_SPACE);
            int32_t limit_w = (int32_t)lav;
            if ((tk->flags & RD_TOK_FLAG_HANGABLE) != 0u
                && (tk->flags & RD_TOK_FLAG_CAN_BREAK_AFTER) != 0u) {
                limit_w += hang_px;
            }

            if (!is_ignorable_space && next_dx > limit_w) {
                /* Token i overflows current line */
                if (!have_break && i == cursor) {
                    /* Single first token exceeds entire line width: take at least 1 token */
                    fallback_t1 = cursor;
                    while (fallback_t1 + 1u < B->tok_count
                           && B->toks[fallback_t1 + 1u].tok_kind == (uint8_t)RD_TOK_FOOTNOTE) {
                        fallback_t1++;
                    }
                }
                break;
            }

            if (next_dx <= (int32_t)lav || i == cursor) {
                fallback_t1 = i;
            }

            cur_dx    = next_dx;
            has_prev  = true;
            prev_unit = (tk->tok_kind == (uint8_t)RD_TOK_TAB) ? (uint8_t)RD_UNIT_TAB : tk->unit_kind;

            if ((tk->flags & RD_TOK_FLAG_CAN_BREAK_AFTER) != 0u) {
                have_break = true;
                best_t1    = i;
            }
        }

        uint32_t chosen_t1 = have_break ? best_t1 : fallback_t1;

        rd_item_t line_it;
        build_item_from_tok_range(B, cursor, chosen_t1, seg_end, lx0, ps,
                                  first_line && is_para_first_seg, &line_it);
        err = push_seg_line(B, &line_it);
        if (err != IKB_OK) {
            return err;
        }

        prev_span      = last_span;
        last_span.t0   = cursor;
        last_span.t1   = chosen_t1;
        last_span.x0   = lx0;
        last_span.avail_w = lav;
        last_span.is_first = (first_line && is_para_first_seg);

        cursor     = chosen_t1 + 1u;
        first_line = false;
    }

    /* §8.3(3) avoid_lone_last_char with all 3 guards:
     *   1. >= 2 lines in segment & previous line ended by auto-wrap (not U+2028;
     *      and current segment is not a soft-break line or code/heading).
     *   2. After pulling 1 char, previous line's new slack <= avail_w * 35 / 100.
     *   3. After pulling 1 char, previous line's new trailing char is NOT prohibit-end. */
    if (L->cfg.avoid_lone_last_char
        && !ps->is_code
        && ps->heading_level == 0u
        && !is_soft_break_end
        && B->seg_line_count >= 2u
        && is_lone_last_cjk_slice(B, last_span.t0, last_span.t1)
        && prev_span.t1 > prev_span.t0) {
        /* Find nearest legal break boundary b < prev_span.t1 pulling 1 CJK char/cluster */
        uint32_t cand = prev_span.t1;
        while (cand > prev_span.t0) {
            cand--;
            if ((B->toks[cand].flags & RD_TOK_FLAG_CAN_BREAK_AFTER) == 0u) {
                continue;
            }
            /* Guard 3: new trailing token of previous line must not be NO_END */
            uint32_t check_end = cand;
            while (check_end > prev_span.t0 && B->toks[check_end].unit_kind == (uint8_t)RD_UNIT_SPACE) {
                check_end--;
            }
            if ((B->toks[check_end].flags & RD_TOK_FLAG_NO_END) != 0u) {
                break;
            }

            /* Guard 2: new slack of previous line <= prev_avail_w * 35 / 100 */
            int32_t new_prev_w = measure_token_slice(B, prev_span.t0, cand, false, NULL);
            int32_t new_prev_slack = (int32_t)prev_span.avail_w - new_prev_w;
            if (new_prev_slack < 0
                || (int64_t)new_prev_slack * 100 > (int64_t)prev_span.avail_w * 35) {
                break;
            }

            /* Fit guard on last line */
            uint32_t new_last_t0 = cand + 1u;
            while (new_last_t0 <= last_span.t1 && B->toks[new_last_t0].unit_kind == (uint8_t)RD_UNIT_SPACE) {
                new_last_t0++;
            }
            if (new_last_t0 <= last_span.t1) {
                int32_t new_last_w = measure_token_slice(B, new_last_t0, last_span.t1, false, NULL);
                if (new_last_w <= (int32_t)last_span.avail_w + hang_px) {
                    build_item_from_tok_range(B, prev_span.t0, cand, seg_end,
                                              prev_span.x0, ps, prev_span.is_first,
                                              &B->seg_lines[B->seg_line_count - 2u]);
                    build_item_from_tok_range(B, new_last_t0, last_span.t1, seg_end,
                                              last_span.x0, ps, false,
                                              &B->seg_lines[B->seg_line_count - 1u]);
                    prev_span.t1 = cand;
                    last_span.t0 = new_last_t0;
                }
            }
            break;
        }
    }

    /* Finalize each line via rd_shape_line_ex() and place onto pages */
    for (uint32_t idx = 0u; idx < B->seg_line_count; idx++) {
        bool is_first_seg_line = (idx == 0u);
        bool is_last_seg_line  = (idx + 1u == B->seg_line_count);
        int16_t indent = (is_first_seg_line && first_line_indent > 0 && first_line_indent < block_avail_w)
                       ? first_line_indent
                       : 0;
        int16_t lx0 = (int16_t)(block_x0 + indent);
        int16_t lav = (int16_t)(block_avail_w - indent);
        if (lav < 1) lav = 1;

        /* Only auto-wrapped interior lines get justified (never paragraph end or U+2028 end) */
        bool allow_justify = !is_last_seg_line;
        finalize_text_item(B, &B->seg_lines[idx], lx0, lav, ps, allow_justify);

        int32_t vgap = is_first_seg_line ? first_line_gap_before : (int32_t)L->eff_line_gap;
        err = place_vertical_item(B, B->seg_lines[idx], vgap);
        if (err != IKB_OK) {
            return err;
        }
    }
    return IKB_OK;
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
                                     uint32_t para_start,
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

        ikb_err_t err = layout_hard_segment(B, para_start, seg_start, seg_end, ps,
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
            ikb_err_t err = layout_text_subpara(B, p_start, sub_start, img.text_offset, &ps,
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
            ikb_err_t err = layout_text_subpara(B, p_start, sub_start, p_end, &ps,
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

    if (B.toks != NULL) {
        alloc->free(alloc->ctx, B.toks);
    }
    if (B.seg_lines != NULL) {
        alloc->free(alloc->ctx, B.seg_lines);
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
