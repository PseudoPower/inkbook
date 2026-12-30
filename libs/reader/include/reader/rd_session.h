#ifndef RD_SESSION_H
#define RD_SESSION_H

#include "reader/rd_render.h"
#include "reader/rd_source.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Top-level reading session state machine (design.md §8.5)
 * ------------------------------------------------------------------------- */
typedef void (*rd_missing_chapter_cb)(void *ctx, uint32_t chapter_index, uint32_t chapter_uid);

typedef struct {
    const rd_source_t        *source;
    const rd_font_t          *font;
    const rd_image_decoder_t *image_decoder;
    const ikb_alloc_t        *alloc;
    const ikb_alloc_t        *scratch_alloc;
    rd_layout_cfg_t           layout_cfg;
    bool                      keep_adjacent_layouts;
    uint16_t                  full_refresh_interval; /* 0 = only on image pages */
    rd_missing_chapter_cb     on_missing_chapter;
    void                     *missing_ctx;
    rd_clock_us_fn            clock_fn;
    void                     *clock_ctx;
} rd_session_cfg_t;

typedef struct {
    bool               valid;
    bool               missing;
    uint32_t           chapter_index;
    uint32_t           chapter_uid;
    ikc_reader_t       reader;
    void              *owner_buf;
    ikc_chapter_view_t view;
    rd_layout_t        layout;
    uint32_t           open_us;
    uint32_t           read_us;
    uint32_t           layout_us;
} rd_chapter_slot_t;

typedef struct {
    rd_source_t        source;
    rd_font_t          font;
    rd_image_decoder_t image_decoder;
    bool               has_image_decoder;
    ikb_alloc_t        alloc;
    ikb_alloc_t        scratch_alloc;
    rd_layout_cfg_t    layout_cfg;
    bool               keep_adjacent_layouts;
    uint16_t           full_refresh_interval;
    uint16_t           fast_turn_streak;
    rd_missing_chapter_cb on_missing_chapter;
    void              *missing_ctx;
    rd_clock_us_fn     clock_fn;
    void              *clock_ctx;

    uint32_t           chapter_count;
    uint64_t          *prefix_bytes; /* length chapter_count + 1 */
    uint32_t          *chapter_uids; /* length chapter_count */
    bool               borrowed_index; /* immutable arrays owned by the .ikb source */

    rd_chapter_slot_t  cur;
    rd_chapter_slot_t  prev_cache;
    rd_chapter_slot_t  next_cache;
    rd_image_cache_t   image_cache;

    uint32_t           cur_page;
    uint32_t           anchor_offset; /* updated ONLY on open/turn/jump, NEVER on relayout */
    rd_timings_t       last_timings;
    bool               active;
} rd_session_t;

void      rd_session_cfg_default(rd_session_cfg_t *out_cfg);

ikb_err_t rd_session_open(rd_session_t *s, const rd_session_cfg_t *cfg,
                          const rd_position_t *init_pos);
void      rd_session_close(rd_session_t *s);

/* Navigation (updates anchor_offset to resulting page's top text_offset) */
ikb_err_t rd_session_next_page(rd_session_t *s);
ikb_err_t rd_session_prev_page(rd_session_t *s);
ikb_err_t rd_session_goto_chapter(rd_session_t *s, uint32_t chapter_index, uint32_t text_offset);
ikb_err_t rd_session_goto_page(rd_session_t *s, uint32_t page_index);
ikb_err_t rd_session_goto_position(rd_session_t *s, const rd_position_t *pos);
/* A failed reload leaves the current chapter intact. The source must allow
 * a second open of the same chapter until the old reader can be closed. */
ikb_err_t rd_session_reload_chapter(rd_session_t *s);

/* Relayout operations (read anchor_offset, NEVER overwrite anchor_offset!) */
ikb_err_t rd_session_set_font_size(rd_session_t *s, uint16_t base_size_px);
ikb_err_t rd_session_set_font(rd_session_t *s, const rd_font_t *font);
ikb_err_t rd_session_set_image_mode(rd_session_t *s, uint8_t image_mode);
ikb_err_t rd_session_set_layout_cfg(rd_session_t *s, const rd_layout_cfg_t *cfg);

/* State, footnotes, and rendering */
/* During a cache miss this returns the pending resume position. */
ikb_err_t rd_session_get_position(const rd_session_t *s, rd_position_t *out_pos);
ikb_err_t rd_session_get_page_info(const rd_session_t *s, rd_page_info_t *out_info);
uint16_t  rd_session_get_page_footnotes(const rd_session_t *s,
                                        rd_page_footnote_t *out_notes,
                                        uint16_t max_notes);
const rd_layout_t *rd_session_current_layout(const rd_session_t *s);

ikb_err_t rd_session_render_page(rd_session_t *s, const rd_draw_ops_t *ops, void *ctx);
ikb_err_t rd_session_raster_page(rd_session_t *s, rd_fb_t *fb);

#ifdef __cplusplus
}
#endif

#endif /* RD_SESSION_H */
