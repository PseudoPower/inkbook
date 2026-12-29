#include "rd_internal.h"

/* -------------------------------------------------------------------------
 * Built-in .ikb whole-book rd_source_t adapter (design.md §8.1)
 * ------------------------------------------------------------------------- */
static uint32_t ikb_src_chapter_count(void *ctx) {
    const rd_ikb_source_t *st = (const rd_ikb_source_t *)ctx;
    if (st == NULL || st->book == NULL) {
        return 0u;
    }
    return st->chapter_count;
}

static ikb_err_t ikb_src_chapter_meta(void *ctx, uint32_t index, rd_chapter_meta_t *out) {
    const rd_ikb_source_t *st = (const rd_ikb_source_t *)ctx;
    if (st == NULL || st->book == NULL || out == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (index >= st->chapter_count) {
        return IKB_ERR_NOT_FOUND;
    }
    ikb_chapter_entry_t entry;
    ikb_err_t err = ikb_get_chapter_entry(st->book, index, &entry);
    if (err != IKB_OK) {
        return err;
    }
    out->chapter_uid   = entry.chapter_uid;
    out->text_raw_size = entry.text_raw_size;
    out->flags         = entry.flags;
    out->missing       = ikb_chapter_entry_is_missing(&entry);
    return IKB_OK;
}

static ikb_err_t ikb_src_open_chapter(void *ctx, uint32_t index, ikc_reader_t *out_ch) {
    const rd_ikb_source_t *st = (const rd_ikb_source_t *)ctx;
    if (st == NULL || st->book == NULL || out_ch == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    return ikb_open_chapter(st->book, index, out_ch);
}

static void ikb_src_close_chapter(void *ctx, uint32_t index, ikc_reader_t *ch) {
    (void)ctx;
    (void)index;
    if (ch != NULL) {
        memset(ch, 0, sizeof(*ch));
    }
}

ikb_err_t rd_source_from_ikb(rd_ikb_source_t *st, const ikb_reader_t *book,
                             const ikb_alloc_t *alloc, rd_source_t *out_src) {
    if (st == NULL || book == NULL || out_src == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    memset(st, 0, sizeof(*st));
    memset(out_src, 0, sizeof(*out_src));

    /* Mandatory Level-2 index verification on open (design.md §8.1) */
    ikb_err_t err = ikb_verify_index(book);
    if (err != IKB_OK) {
        return err;
    }

    uint32_t count = book->hdr.chapter_count;
    uint64_t *prefix = NULL;
    if (alloc != NULL && alloc->alloc != NULL && alloc->free != NULL) {
        size_t slots = (size_t)count + 1u;
        size_t bytes = 0u;
        if (!rd_mul_size(slots, sizeof(uint64_t), &bytes)) {
            return IKB_ERR_LIMIT;
        }
        prefix = (uint64_t *)alloc->alloc(alloc->ctx, bytes);
        if (prefix == NULL) {
            return IKB_ERR_NOMEM;
        }
        st->alloc = *alloc;
    }

    uint64_t acc = 0ull;
    if (prefix != NULL) {
        prefix[0] = 0ull;
    }
    for (uint32_t i = 0u; i < count; i++) {
        ikb_chapter_entry_t entry;
        err = ikb_get_chapter_entry(book, i, &entry);
        if (err != IKB_OK) {
            if (prefix != NULL) {
                st->alloc.free(st->alloc.ctx, prefix);
            }
            return err;
        }
        acc += (uint64_t)entry.text_raw_size;
        if (prefix != NULL) {
            prefix[i + 1u] = acc;
        }
    }

    st->book          = book;
    st->prefix_bytes  = prefix;
    st->total_bytes   = acc;
    st->chapter_count = count;

    out_src->chapter_count = ikb_src_chapter_count;
    out_src->chapter_meta  = ikb_src_chapter_meta;
    out_src->open_chapter  = ikb_src_open_chapter;
    out_src->close_chapter = ikb_src_close_chapter;
    out_src->ctx           = st;
    return IKB_OK;
}

void rd_source_ikb_free(rd_ikb_source_t *st) {
    if (st == NULL) {
        return;
    }
    if (st->prefix_bytes != NULL && st->alloc.free != NULL) {
        st->alloc.free(st->alloc.ctx, st->prefix_bytes);
    }
    memset(st, 0, sizeof(*st));
}

ikb_err_t rd_source_ikb_progress_bytes(const rd_ikb_source_t *st,
                                       uint32_t chapter_index,
                                       uint32_t chapter_text_offset,
                                       uint64_t *out_done,
                                       uint64_t *out_total) {
    if (st == NULL || st->book == NULL || out_done == NULL || out_total == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (chapter_index >= st->chapter_count) {
        return IKB_ERR_NOT_FOUND;
    }

    uint64_t before = 0ull;
    if (st->prefix_bytes != NULL) {
        before = st->prefix_bytes[chapter_index];
    } else {
        for (uint32_t i = 0u; i < chapter_index; i++) {
            ikb_chapter_entry_t entry;
            ikb_err_t err = ikb_get_chapter_entry(st->book, i, &entry);
            if (err != IKB_OK) {
                return err;
            }
            before += (uint64_t)entry.text_raw_size;
        }
    }

    uint64_t done = before + (uint64_t)chapter_text_offset;
    if (done > st->total_bytes) {
        done = st->total_bytes;
    }
    *out_done  = done;
    *out_total = st->total_bytes;
    return IKB_OK;
}

/* -------------------------------------------------------------------------
 * Built-in single .ikc chapter rd_source_t adapter (design.md §8.1)
 * ------------------------------------------------------------------------- */
static uint32_t ikc_src_chapter_count(void *ctx) {
    const rd_ikc_source_t *st = (const rd_ikc_source_t *)ctx;
    return (st != NULL && st->chapter != NULL) ? 1u : 0u;
}

static ikb_err_t ikc_src_chapter_meta(void *ctx, uint32_t index, rd_chapter_meta_t *out) {
    const rd_ikc_source_t *st = (const rd_ikc_source_t *)ctx;
    if (st == NULL || st->chapter == NULL || out == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (index != 0u) {
        return IKB_ERR_NOT_FOUND;
    }
    out->chapter_uid   = st->chapter->hdr.chapter_uid;
    out->text_raw_size = st->chapter->hdr.text_raw_size;
    out->flags         = st->chapter->hdr.flags;
    out->missing       = false;
    return IKB_OK;
}

static ikb_err_t ikc_src_open_chapter(void *ctx, uint32_t index, ikc_reader_t *out_ch) {
    const rd_ikc_source_t *st = (const rd_ikc_source_t *)ctx;
    if (st == NULL || st->chapter == NULL || out_ch == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (index != 0u) {
        return IKB_ERR_NOT_FOUND;
    }
    *out_ch = *st->chapter;
    return IKB_OK;
}

static void ikc_src_close_chapter(void *ctx, uint32_t index, ikc_reader_t *ch) {
    (void)ctx;
    (void)index;
    if (ch != NULL) {
        memset(ch, 0, sizeof(*ch));
    }
}

ikb_err_t rd_source_from_ikc(rd_ikc_source_t *st, const ikc_reader_t *chapter,
                             rd_source_t *out_src) {
    if (st == NULL || chapter == NULL || out_src == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    st->chapter = chapter;
    out_src->chapter_count = ikc_src_chapter_count;
    out_src->chapter_meta  = ikc_src_chapter_meta;
    out_src->open_chapter  = ikc_src_open_chapter;
    out_src->close_chapter = ikc_src_close_chapter;
    out_src->ctx           = st;
    return IKB_OK;
}
