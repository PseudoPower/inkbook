#ifndef RD_SOURCE_H
#define RD_SOURCE_H

#include "ikb/ikb_book.h"
#include "ikb/ikb_chapter.h"
#include "reader/rd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Unified content source abstraction (design.md §8.1)
 * Masks the difference between a local .ikb book and streaming .ikc chapters.
 * ------------------------------------------------------------------------- */
typedef struct {
    uint32_t chapter_uid;
    uint32_t text_raw_size; /* expected raw UTF-8 size or 0 when missing */
    uint16_t flags;
    bool     missing;       /* missing placeholder / not yet cached */
} rd_chapter_meta_t;

typedef struct {
    uint32_t  (*chapter_count)(void *ctx);
    ikb_err_t (*chapter_meta)(void *ctx, uint32_t index, rd_chapter_meta_t *out);
    ikb_err_t (*open_chapter)(void *ctx, uint32_t index, ikc_reader_t *out_ch);
    void      (*close_chapter)(void *ctx, uint32_t index, ikc_reader_t *ch);
    void     *ctx;
} rd_source_t;

/* -------------------------------------------------------------------------
 * Built-in .ikb whole-book source adapter (design.md §8.1)
 * One verified scan computes the total and optionally caches the UID and
 * prefix arrays. Sessions borrow the immutable cache. Close all sessions
 * before freeing the source, and keep its book unchanged for its lifetime.
 * ------------------------------------------------------------------------- */
typedef struct {
    const ikb_reader_t *book;
    ikb_alloc_t         alloc;
    uint64_t           *prefix_bytes; /* length chapter_count + 1 if allocated */
    uint32_t           *chapter_uids; /* length chapter_count if allocated */
    uint64_t            total_bytes;
    uint32_t            chapter_count;
} rd_ikb_source_t;

ikb_err_t rd_source_from_ikb(rd_ikb_source_t *st, const ikb_reader_t *book,
                             const ikb_alloc_t *alloc, rd_source_t *out_src);
void      rd_source_ikb_free(rd_ikb_source_t *st);

/* O(1) prefix sum accessor when prefix_bytes was cached (or O(index) fallback) */
ikb_err_t rd_source_ikb_progress_bytes(const rd_ikb_source_t *st,
                                       uint32_t chapter_index,
                                       uint32_t chapter_text_offset,
                                       uint64_t *out_done,
                                       uint64_t *out_total);

/* -------------------------------------------------------------------------
 * Built-in single .ikc chapter source adapter (design.md §8.1)
 * ------------------------------------------------------------------------- */
typedef struct {
    const ikc_reader_t *chapter;
} rd_ikc_source_t;

ikb_err_t rd_source_from_ikc(rd_ikc_source_t *st, const ikc_reader_t *chapter,
                             rd_source_t *out_src);

#ifdef __cplusplus
}
#endif

#endif /* RD_SOURCE_H */
