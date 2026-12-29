#include "rd_internal.h"

void rd_session_cfg_default(rd_session_cfg_t *out_cfg) {
    if (out_cfg == NULL) {
        return;
    }
    memset(out_cfg, 0, sizeof(*out_cfg));
    rd_layout_cfg_default(&out_cfg->layout_cfg);
    out_cfg->keep_adjacent_layouts = false;
    out_cfg->full_refresh_interval = 0u;
}

static uint64_t session_now_us(const rd_session_t *s) {
    if (s != NULL && s->clock_fn != NULL) {
        return s->clock_fn(s->clock_ctx);
    }
    return 0ull;
}

static uint32_t elapsed_us(uint64_t t0, uint64_t t1) {
    if (t1 <= t0) {
        return 0u;
    }
    uint64_t d = t1 - t0;
    return (d > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)d;
}

static void free_chapter_slot(rd_session_t *s, rd_chapter_slot_t *slot) {
    if (slot == NULL || !slot->valid) {
        return;
    }
    rd_layout_free(&slot->layout);
    if (slot->owner_buf != NULL && s->alloc.free != NULL) {
        s->alloc.free(s->alloc.ctx, slot->owner_buf);
    }
    if (!slot->missing && s->source.close_chapter != NULL) {
        s->source.close_chapter(s->source.ctx, slot->chapter_index, &slot->reader);
    }
    memset(slot, 0, sizeof(*slot));
}

static ikb_err_t load_chapter_into_slot(rd_session_t *s, uint32_t chapter_index,
                                        rd_chapter_slot_t *slot) {
    free_chapter_slot(s, slot);
    if (chapter_index >= s->chapter_count) {
        return IKB_ERR_NOT_FOUND;
    }

    uint64_t t0 = session_now_us(s);
    ikb_err_t err = s->source.open_chapter(s->source.ctx, chapter_index, &slot->reader);
    uint64_t t1 = session_now_us(s);
    slot->open_us = elapsed_us(t0, t1);

    if (err == IKB_ERR_NOT_FOUND) {
        /* §8.5: missing / uncached chapter displays placeholder & notifies host */
        slot->valid         = true;
        slot->missing       = true;
        slot->chapter_index = chapter_index;
        slot->chapter_uid   = s->chapter_uids[chapter_index];
        return IKB_OK;
    }
    if (err != IKB_OK) {
        memset(slot, 0, sizeof(*slot));
        return err;
    }

    uint64_t t2 = session_now_us(s);
    err = ikc_load_meta_and_text(&slot->reader, &s->alloc, &s->scratch_alloc,
                                 &slot->owner_buf, &slot->view);
    uint64_t t3 = session_now_us(s);
    slot->read_us = elapsed_us(t2, t3);
    if (err != IKB_OK) {
        if (s->source.close_chapter != NULL) {
            s->source.close_chapter(s->source.ctx, chapter_index, &slot->reader);
        }
        memset(slot, 0, sizeof(*slot));
        return err;
    }

    uint64_t t4 = session_now_us(s);
    err = rd_layout_build(&slot->layout, &slot->view, &s->font, &s->layout_cfg, &s->alloc);
    uint64_t t5 = session_now_us(s);
    slot->layout_us = elapsed_us(t4, t5);
    if (err != IKB_OK) {
        s->alloc.free(s->alloc.ctx, slot->owner_buf);
        if (s->source.close_chapter != NULL) {
            s->source.close_chapter(s->source.ctx, chapter_index, &slot->reader);
        }
        memset(slot, 0, sizeof(*slot));
        return err;
    }

    slot->valid         = true;
    slot->missing       = false;
    slot->chapter_index = chapter_index;
    slot->chapter_uid   = slot->view.chapter_uid;
    return IKB_OK;
}

static void record_slot_timings(rd_session_t *s, const rd_chapter_slot_t *slot) {
    s->last_timings.open_us   = slot->open_us;
    s->last_timings.read_us   = slot->read_us;
    s->last_timings.layout_us = slot->layout_us;
    s->last_timings.image_us  = 0u;
    s->last_timings.raster_us = 0u;
}

static void notify_if_missing(rd_session_t *s) {
    if (s->cur.valid && s->cur.missing && s->on_missing_chapter != NULL) {
        s->on_missing_chapter(s->missing_ctx, s->cur.chapter_index, s->cur.chapter_uid);
    }
}

static void move_chapter_slot(rd_chapter_slot_t *dst, rd_chapter_slot_t *src) {
    *dst = *src;
    if (dst->valid && !dst->missing) {
        dst->layout.view = &dst->view;
    }
    memset(src, 0, sizeof(*src));
}

static ikb_err_t switch_to_chapter(rd_session_t *s, uint32_t target_index) {
    if (target_index >= s->chapter_count) {
        return IKB_ERR_NOT_FOUND;
    }
    if (s->cur.valid && s->cur.chapter_index == target_index) {
        return IKB_OK;
    }

    /* Reuse adjacent cached layouts when stepping by +/-1 */
    if (s->keep_adjacent_layouts && s->cur.valid) {
        if (s->next_cache.valid && s->next_cache.chapter_index == target_index) {
            free_chapter_slot(s, &s->prev_cache);
            move_chapter_slot(&s->prev_cache, &s->cur);
            move_chapter_slot(&s->cur, &s->next_cache);
            /* Cached hit: zero open/read/layout time on this turn */
            s->last_timings.open_us   = 0u;
            s->last_timings.read_us   = 0u;
            s->last_timings.layout_us = 0u;
            s->last_timings.image_us  = 0u;
            s->last_timings.raster_us = 0u;
            rd_image_cache_clear(&s->image_cache);
            notify_if_missing(s);
            return IKB_OK;
        }
        if (s->prev_cache.valid && s->prev_cache.chapter_index == target_index) {
            free_chapter_slot(s, &s->next_cache);
            move_chapter_slot(&s->next_cache, &s->cur);
            move_chapter_slot(&s->cur, &s->prev_cache);
            s->last_timings.open_us   = 0u;
            s->last_timings.read_us   = 0u;
            s->last_timings.layout_us = 0u;
            s->last_timings.image_us  = 0u;
            s->last_timings.raster_us = 0u;
            rd_image_cache_clear(&s->image_cache);
            notify_if_missing(s);
            return IKB_OK;
        }
    }

    rd_chapter_slot_t next_slot;
    memset(&next_slot, 0, sizeof(next_slot));
    ikb_err_t err = load_chapter_into_slot(s, target_index, &next_slot);
    if (err != IKB_OK) {
        return err;
    }

    if (s->keep_adjacent_layouts && s->cur.valid) {
        if (target_index == s->cur.chapter_index + 1u) {
            free_chapter_slot(s, &s->prev_cache);
            move_chapter_slot(&s->prev_cache, &s->cur);
            free_chapter_slot(s, &s->next_cache);
        } else if (s->cur.chapter_index == target_index + 1u) {
            free_chapter_slot(s, &s->next_cache);
            move_chapter_slot(&s->next_cache, &s->cur);
            free_chapter_slot(s, &s->prev_cache);
        } else {
            free_chapter_slot(s, &s->prev_cache);
            free_chapter_slot(s, &s->next_cache);
            free_chapter_slot(s, &s->cur);
        }
    } else {
        free_chapter_slot(s, &s->prev_cache);
        free_chapter_slot(s, &s->next_cache);
        free_chapter_slot(s, &s->cur);
    }

    move_chapter_slot(&s->cur, &next_slot);
    rd_image_cache_clear(&s->image_cache);
    record_slot_timings(s, &s->cur);
    notify_if_missing(s);
    return IKB_OK;
}

/* Update anchor ONLY after open / page turn / explicit jump (§8.5) */
static void update_anchor_from_current_page(rd_session_t *s) {
    if (s->cur.missing) {
        s->anchor_offset = 0u;
    } else {
        s->anchor_offset = rd_layout_page_offset(&s->cur.layout, s->cur_page);
    }
}

ikb_err_t rd_session_open(rd_session_t *s, const rd_session_cfg_t *cfg,
                          const rd_position_t *init_pos) {
    if (s == NULL || cfg == NULL || cfg->source == NULL || cfg->font == NULL
        || cfg->alloc == NULL || cfg->alloc->alloc == NULL || cfg->alloc->free == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (cfg->source->chapter_count == NULL
        || cfg->source->chapter_meta == NULL
        || cfg->source->open_chapter == NULL
        || cfg->font->resolve == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    memset(s, 0, sizeof(*s));
    s->source = *cfg->source;
    s->font   = *cfg->font;
    if (cfg->image_decoder != NULL && cfg->image_decoder->decode != NULL) {
        s->image_decoder     = *cfg->image_decoder;
        s->has_image_decoder = true;
    }
    s->alloc                 = *cfg->alloc;
    s->scratch_alloc         = (cfg->scratch_alloc != NULL && cfg->scratch_alloc->alloc != NULL)
                             ? *cfg->scratch_alloc
                             : *cfg->alloc;
    s->layout_cfg            = cfg->layout_cfg;
    s->keep_adjacent_layouts = cfg->keep_adjacent_layouts;
    s->full_refresh_interval = cfg->full_refresh_interval;
    s->on_missing_chapter    = cfg->on_missing_chapter;
    s->missing_ctx           = cfg->missing_ctx;
    s->clock_fn              = cfg->clock_fn;
    s->clock_ctx             = cfg->clock_ctx;

    rd_image_cache_init(&s->image_cache, &s->alloc);

    uint32_t count = s->source.chapter_count(s->source.ctx);
    if (count == 0u) {
        return IKB_ERR_FORMAT;
    }
    s->chapter_count = count;

    size_t pref_bytes = 0u;
    size_t uid_bytes  = 0u;
    if (!rd_mul_size((size_t)count + 1u, sizeof(uint64_t), &pref_bytes)
        || !rd_mul_size((size_t)count, sizeof(uint32_t), &uid_bytes)) {
        return IKB_ERR_LIMIT;
    }

    s->prefix_bytes = (uint64_t *)s->alloc.alloc(s->alloc.ctx, pref_bytes);
    s->chapter_uids = (uint32_t *)s->alloc.alloc(s->alloc.ctx, uid_bytes);
    if (s->prefix_bytes == NULL || s->chapter_uids == NULL) {
        rd_session_close(s);
        return IKB_ERR_NOMEM;
    }

    uint64_t acc = 0ull;
    s->prefix_bytes[0] = 0ull;
    for (uint32_t i = 0u; i < count; i++) {
        rd_chapter_meta_t meta;
        ikb_err_t err = s->source.chapter_meta(s->source.ctx, i, &meta);
        if (err != IKB_OK) {
            rd_session_close(s);
            return err;
        }
        s->chapter_uids[i] = meta.chapter_uid;
        acc += (uint64_t)meta.text_raw_size;
        s->prefix_bytes[i + 1u] = acc;
    }

    s->active = true;

    uint32_t target_idx = 0u;
    uint32_t target_off = 0u;
    if (init_pos != NULL) {
        for (uint32_t i = 0u; i < count; i++) {
            if (s->chapter_uids[i] == init_pos->chapter_uid) {
                target_idx = i;
                target_off = init_pos->text_offset;
                break;
            }
        }
    }

    ikb_err_t err = switch_to_chapter(s, target_idx);
    if (err != IKB_OK) {
        rd_session_close(s);
        return err;
    }

    if (s->cur.missing) {
        s->cur_page      = 0u;
        s->anchor_offset = 0u;
    } else {
        s->cur_page = rd_layout_page_at(&s->cur.layout, target_off);
        update_anchor_from_current_page(s);
    }
    return IKB_OK;
}

void rd_session_close(rd_session_t *s) {
    if (s == NULL) {
        return;
    }
    rd_image_cache_clear(&s->image_cache);
    free_chapter_slot(s, &s->cur);
    free_chapter_slot(s, &s->prev_cache);
    free_chapter_slot(s, &s->next_cache);
    if (s->prefix_bytes != NULL && s->alloc.free != NULL) {
        s->alloc.free(s->alloc.ctx, s->prefix_bytes);
    }
    if (s->chapter_uids != NULL && s->alloc.free != NULL) {
        s->alloc.free(s->alloc.ctx, s->chapter_uids);
    }
    memset(s, 0, sizeof(*s));
}

ikb_err_t rd_session_next_page(rd_session_t *s) {
    if (s == NULL || !s->active) {
        return IKB_ERR_INVALID_ARG;
    }
    if (!s->cur.missing && s->cur_page + 1u < s->cur.layout.page_count) {
        s->cur_page++;
        s->last_timings.open_us   = 0u;
        s->last_timings.read_us   = 0u;
        s->last_timings.layout_us = 0u;
        s->last_timings.image_us  = 0u;
        s->last_timings.raster_us = 0u;
        update_anchor_from_current_page(s);
        return IKB_OK;
    }

    if (s->cur.chapter_index + 1u >= s->chapter_count) {
        return IKB_ERR_NOT_FOUND;
    }
    ikb_err_t err = switch_to_chapter(s, s->cur.chapter_index + 1u);
    if (err != IKB_OK) {
        return err;
    }
    s->cur_page = 0u;
    update_anchor_from_current_page(s);
    return IKB_OK;
}

ikb_err_t rd_session_prev_page(rd_session_t *s) {
    if (s == NULL || !s->active) {
        return IKB_ERR_INVALID_ARG;
    }
    if (!s->cur.missing && s->cur_page > 0u) {
        s->cur_page--;
        s->last_timings.open_us   = 0u;
        s->last_timings.read_us   = 0u;
        s->last_timings.layout_us = 0u;
        s->last_timings.image_us  = 0u;
        s->last_timings.raster_us = 0u;
        update_anchor_from_current_page(s);
        return IKB_OK;
    }

    if (s->cur.chapter_index == 0u) {
        return IKB_ERR_NOT_FOUND;
    }
    ikb_err_t err = switch_to_chapter(s, s->cur.chapter_index - 1u);
    if (err != IKB_OK) {
        return err;
    }
    if (s->cur.missing || s->cur.layout.page_count == 0u) {
        s->cur_page = 0u;
    } else {
        s->cur_page = s->cur.layout.page_count - 1u;
    }
    update_anchor_from_current_page(s);
    return IKB_OK;
}

ikb_err_t rd_session_goto_chapter(rd_session_t *s, uint32_t chapter_index, uint32_t text_offset) {
    if (s == NULL || !s->active) {
        return IKB_ERR_INVALID_ARG;
    }
    if (chapter_index >= s->chapter_count) {
        return IKB_ERR_NOT_FOUND;
    }
    bool same_ch = (s->cur.valid && s->cur.chapter_index == chapter_index);
    ikb_err_t err = switch_to_chapter(s, chapter_index);
    if (err != IKB_OK) {
        return err;
    }
    if (same_ch) {
        s->last_timings.open_us   = 0u;
        s->last_timings.read_us   = 0u;
        s->last_timings.layout_us = 0u;
    }
    if (s->cur.missing) {
        s->cur_page      = 0u;
        s->anchor_offset = 0u;
    } else {
        s->cur_page = rd_layout_page_at(&s->cur.layout, text_offset);
        update_anchor_from_current_page(s);
    }
    return IKB_OK;
}

ikb_err_t rd_session_goto_page(rd_session_t *s, uint32_t page_index) {
    if (s == NULL || !s->active || !s->cur.valid) {
        return IKB_ERR_INVALID_ARG;
    }
    uint32_t total = s->cur.missing ? 1u : s->cur.layout.page_count;
    if (page_index >= total) {
        return IKB_ERR_NOT_FOUND;
    }
    s->cur_page = page_index;
    s->last_timings.open_us   = 0u;
    s->last_timings.read_us   = 0u;
    s->last_timings.layout_us = 0u;
    s->last_timings.image_us  = 0u;
    s->last_timings.raster_us = 0u;
    update_anchor_from_current_page(s);
    return IKB_OK;
}

ikb_err_t rd_session_goto_position(rd_session_t *s, const rd_position_t *pos) {
    if (s == NULL || !s->active || pos == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    for (uint32_t i = 0u; i < s->chapter_count; i++) {
        if (s->chapter_uids[i] == pos->chapter_uid) {
            return rd_session_goto_chapter(s, i, pos->text_offset);
        }
    }
    return IKB_ERR_NOT_FOUND;
}

ikb_err_t rd_session_reload_chapter(rd_session_t *s) {
    if (s == NULL || !s->active || !s->cur.valid) {
        return IKB_ERR_INVALID_ARG;
    }
    uint32_t idx = s->cur.chapter_index;
    uint32_t saved_anchor = s->anchor_offset;
    free_chapter_slot(s, &s->cur);
    rd_image_cache_clear(&s->image_cache);

    ikb_err_t err = load_chapter_into_slot(s, idx, &s->cur);
    if (err != IKB_OK) {
        return err;
    }
    /* Refresh prefix_bytes if chapter was previously missing with 0 expected size */
    if (!s->cur.missing) {
        uint64_t old_ch_sz = s->prefix_bytes[idx + 1u] - s->prefix_bytes[idx];
        if (old_ch_sz != (uint64_t)s->cur.view.text_size) {
            int64_t diff = (int64_t)s->cur.view.text_size - (int64_t)old_ch_sz;
            for (uint32_t k = idx + 1u; k <= s->chapter_count; k++) {
                s->prefix_bytes[k] = (uint64_t)((int64_t)s->prefix_bytes[k] + diff);
            }
        }
    }
    record_slot_timings(s, &s->cur);
    notify_if_missing(s);
    if (s->cur.missing) {
        s->cur_page = 0u;
    } else {
        s->cur_page = rd_layout_page_at(&s->cur.layout, saved_anchor);
    }
    return IKB_OK;
}

/* -------------------------------------------------------------------------
 * Relayout operations: read s->anchor_offset, NEVER overwrite it! (§8.5)
 * ------------------------------------------------------------------------- */
static ikb_err_t relayout_preserving_anchor(rd_session_t *s) {
    free_chapter_slot(s, &s->prev_cache);
    free_chapter_slot(s, &s->next_cache);

    if (!s->cur.valid || s->cur.missing) {
        s->cur_page = 0u;
        return IKB_OK;
    }

    rd_layout_t new_layout;
    memset(&new_layout, 0, sizeof(new_layout));
    uint64_t t0 = session_now_us(s);
    ikb_err_t err = rd_layout_build(&new_layout, &s->cur.view, &s->font, &s->layout_cfg, &s->alloc);
    uint64_t t1 = session_now_us(s);
    if (err != IKB_OK) {
        return err;
    }

    rd_layout_free(&s->cur.layout);
    s->cur.layout    = new_layout;
    s->cur.layout_us = elapsed_us(t0, t1);

    s->last_timings.open_us   = 0u;
    s->last_timings.read_us   = 0u;
    s->last_timings.layout_us = s->cur.layout_us;
    s->last_timings.image_us  = 0u;
    s->last_timings.raster_us = 0u;

    /* Locate page containing preserved s->anchor_offset without touching s->anchor_offset */
    s->cur_page = rd_layout_page_at(&s->cur.layout, s->anchor_offset);
    return IKB_OK;
}

ikb_err_t rd_session_set_font_size(rd_session_t *s, uint16_t base_size_px) {
    if (s == NULL || !s->active || base_size_px == 0u) {
        return IKB_ERR_INVALID_ARG;
    }
    if (s->layout_cfg.base_size_px == base_size_px) {
        return IKB_OK;
    }
    uint16_t old_sz = s->layout_cfg.base_size_px;
    s->layout_cfg.base_size_px = base_size_px;
    ikb_err_t err = relayout_preserving_anchor(s);
    if (err != IKB_OK) {
        s->layout_cfg.base_size_px = old_sz;
    }
    return err;
}

ikb_err_t rd_session_set_font(rd_session_t *s, const rd_font_t *font) {
    if (s == NULL || !s->active || font == NULL || font->resolve == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    rd_font_t old_font = s->font;
    s->font = *font;
    ikb_err_t err = relayout_preserving_anchor(s);
    if (err != IKB_OK) {
        s->font = old_font;
    }
    return err;
}

ikb_err_t rd_session_set_image_mode(rd_session_t *s, uint8_t image_mode) {
    if (s == NULL || !s->active || image_mode > (uint8_t)RD_IMAGE_HIDDEN) {
        return IKB_ERR_INVALID_ARG;
    }
    if (s->layout_cfg.image_mode == image_mode) {
        return IKB_OK;
    }
    uint8_t old_mode = s->layout_cfg.image_mode;
    s->layout_cfg.image_mode = image_mode;
    ikb_err_t err = relayout_preserving_anchor(s);
    if (err != IKB_OK) {
        s->layout_cfg.image_mode = old_mode;
    }
    return err;
}

ikb_err_t rd_session_set_layout_cfg(rd_session_t *s, const rd_layout_cfg_t *cfg) {
    if (s == NULL || !s->active || cfg == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    rd_layout_cfg_t old_cfg = s->layout_cfg;
    s->layout_cfg = *cfg;
    ikb_err_t err = relayout_preserving_anchor(s);
    if (err != IKB_OK) {
        s->layout_cfg = old_cfg;
    }
    return err;
}

/* -------------------------------------------------------------------------
 * Session state queries & rendering
 * ------------------------------------------------------------------------- */
ikb_err_t rd_session_get_position(const rd_session_t *s, rd_position_t *out_pos) {
    if (s == NULL || !s->active || out_pos == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    out_pos->chapter_uid = s->cur.chapter_uid;
    out_pos->text_offset = s->cur.missing
                         ? 0u
                         : rd_layout_page_offset(&s->cur.layout, s->cur_page);
    return IKB_OK;
}

ikb_err_t rd_session_get_page_info(const rd_session_t *s, rd_page_info_t *out_info) {
    if (s == NULL || !s->active || out_info == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    memset(out_info, 0, sizeof(*out_info));
    out_info->chapter_index   = s->cur.chapter_index;
    out_info->chapter_uid     = s->cur.chapter_uid;
    out_info->page_index      = s->cur_page;
    out_info->page_count      = s->cur.missing ? 1u : s->cur.layout.page_count;
    out_info->missing_chapter = s->cur.missing;

    uint32_t page_off = s->cur.missing ? 0u : rd_layout_page_offset(&s->cur.layout, s->cur_page);
    uint32_t end_off  = s->cur.missing ? 0u : rd_layout_page_end_offset(&s->cur.layout, s->cur_page);
    out_info->text_offset     = page_off;
    out_info->text_end_offset = end_off;

    uint64_t total = s->prefix_bytes[s->chapter_count];
    uint64_t done  = s->prefix_bytes[s->cur.chapter_index] + (uint64_t)page_off;
    if (done > total) {
        done = total;
    }
    out_info->book_done_bytes  = done;
    out_info->book_total_bytes = total;
    if (total > 0ull) {
        uint64_t pm = (done * 1000ull + total / 2ull) / total;
        if (pm > 1000ull) pm = 1000ull;
        out_info->progress_permille = (uint32_t)pm;
    } else {
        out_info->progress_permille = 1000u;
    }

    bool has_img = (!s->cur.missing) && rd_layout_page_has_images(&s->cur.layout, s->cur_page);
    out_info->has_images     = has_img;
    out_info->footnote_count = s->cur.missing
                             ? 0u
                             : rd_layout_page_footnotes(&s->cur.layout, s->cur_page, NULL, 0u);

    bool periodic_gc16 = (s->full_refresh_interval > 0u)
                      && (s->fast_turn_streak >= s->full_refresh_interval);
    out_info->refresh_hint = (has_img || periodic_gc16) ? RD_REFRESH_GC16 : RD_REFRESH_FAST;
    out_info->timings      = s->last_timings;
    return IKB_OK;
}

uint16_t rd_session_get_page_footnotes(const rd_session_t *s,
                                       rd_page_footnote_t *out_notes,
                                       uint16_t max_notes) {
    if (s == NULL || !s->active || s->cur.missing) {
        return 0u;
    }
    return rd_layout_page_footnotes(&s->cur.layout, s->cur_page, out_notes, max_notes);
}

const rd_layout_t *rd_session_current_layout(const rd_session_t *s) {
    if (s == NULL || !s->active || s->cur.missing) {
        return NULL;
    }
    return &s->cur.layout;
}

ikb_err_t rd_session_render_page(rd_session_t *s, const rd_draw_ops_t *ops, void *ctx) {
    if (s == NULL || !s->active || ops == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (s->cur.missing) {
        return rd_render_missing_page(&s->layout_cfg, &s->font, ops, ctx);
    }
    return rd_render_page(&s->cur.layout, s->cur_page, &s->font, ops, ctx);
}

ikb_err_t rd_session_raster_page(rd_session_t *s, rd_fb_t *fb) {
    if (s == NULL || !s->active || fb == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    uint64_t t0 = session_now_us(s);
    uint32_t img_us = 0u;
    ikb_err_t err;

    if (s->cur.missing) {
        err = rd_raster_missing_page(&s->layout_cfg, &s->font, fb);
    } else {
        const rd_image_decoder_t *dec = s->has_image_decoder ? &s->image_decoder : NULL;
        err = rd_raster_page(&s->cur.layout, s->cur_page, &s->cur.reader, &s->font,
                             dec, &s->image_cache, &s->scratch_alloc,
                             fb, &img_us, s->clock_fn, s->clock_ctx);
    }

    uint64_t t1 = session_now_us(s);
    uint32_t tot_us = elapsed_us(t0, t1);
    s->last_timings.image_us  = img_us;
    s->last_timings.raster_us = (tot_us >= img_us) ? (tot_us - img_us) : 0u;

    if (err == IKB_OK) {
        bool has_img = (!s->cur.missing) && rd_layout_page_has_images(&s->cur.layout, s->cur_page);
        if (has_img || (s->full_refresh_interval > 0u && s->fast_turn_streak >= s->full_refresh_interval)) {
            s->fast_turn_streak = 0u;
        } else if (s->full_refresh_interval > 0u) {
            s->fast_turn_streak++;
        }
    }
    return err;
}
