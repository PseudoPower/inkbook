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

static ikb_err_t alloc_index(const ikb_alloc_t *alloc, uint32_t count,
                             uint64_t **prefix, uint32_t **uids) {
    size_t slots, pref_bytes, uid_bytes;
    if (!rd_add_size((size_t)count, 1u, &slots)
        || !rd_mul_size(slots, sizeof(uint64_t), &pref_bytes)
        || !rd_mul_size((size_t)count, sizeof(uint32_t), &uid_bytes)) {
        return IKB_ERR_LIMIT;
    }
    *prefix = (uint64_t *)alloc->alloc(alloc->ctx, pref_bytes);
    if (*prefix == NULL) return IKB_ERR_NOMEM;
    *uids = (uint32_t *)alloc->alloc(alloc->ctx, uid_bytes);
    if (*uids == NULL) {
        alloc->free(alloc->ctx, *prefix);
        *prefix = NULL;
        return IKB_ERR_NOMEM;
    }
    (*prefix)[0] = 0u;
    return IKB_OK;
}

static void collect_entry(uint32_t index, const ikb_chapter_entry_t *entry, void *ctx) {
    rd_ikb_source_t *st = (rd_ikb_source_t *)ctx;
    st->total_bytes += entry->text_raw_size;
    if (st->prefix_bytes != NULL) {
        st->prefix_bytes[index + 1u] = st->total_bytes;
        st->chapter_uids[index] = entry->chapter_uid;
    }
}

ikb_err_t rd_source_from_ikb(rd_ikb_source_t *st, const ikb_reader_t *book,
                             const ikb_alloc_t *alloc, rd_source_t *out_src) {
    if (st == NULL || book == NULL || out_src == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    memset(st, 0, sizeof(*st));
    memset(out_src, 0, sizeof(*out_src));

    st->chapter_count = book->hdr.chapter_count;
    if (alloc != NULL && alloc->alloc != NULL && alloc->free != NULL) {
        st->alloc = *alloc;
        ikb_err_t err = alloc_index(alloc, st->chapter_count, &st->prefix_bytes, &st->chapter_uids);
        if (err != IKB_OK) return err;
    }
    ikb_err_t err = ikb_scan_index(book, collect_entry, st);
    if (err != IKB_OK) {
        rd_source_ikb_free(st);
        return err;
    }
    st->book = book;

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
        st->alloc.free(st->alloc.ctx, st->chapter_uids);
    }
    memset(st, 0, sizeof(*st));
}

ikb_err_t rd_session_init_index(rd_session_t *s) {
    /* Recognize only the unmodified built-in adapter. A streaming source can
     * override callbacks and supply changing sizes, so it needs private sums. */
    const rd_source_t *src = &s->source;
    const rd_ikb_source_t *book_src = NULL;
    if (src->chapter_count == ikb_src_chapter_count && src->chapter_meta == ikb_src_chapter_meta
        && src->open_chapter == ikb_src_open_chapter && src->close_chapter == ikb_src_close_chapter) {
        book_src = (const rd_ikb_source_t *)src->ctx;
        if (book_src->prefix_bytes != NULL) {
            s->prefix_bytes = book_src->prefix_bytes;
            s->chapter_uids = book_src->chapter_uids;
            s->borrowed_index = true;
            return IKB_OK;
        }
    }

    ikb_err_t err = alloc_index(&s->alloc, s->chapter_count, &s->prefix_bytes, &s->chapter_uids);
    if (err != IKB_OK) return err;
    if (book_src != NULL) {
        /* Source created without an allocator: populate session storage in
         * batches rather than issuing a separate read for every chapter. */
        rd_ikb_source_t tmp = { .prefix_bytes = s->prefix_bytes, .chapter_uids = s->chapter_uids };
        return ikb_scan_index(book_src->book, collect_entry, &tmp);
    }
    for (uint32_t i = 0u; i < s->chapter_count; i++) {
        rd_chapter_meta_t meta;
        err = src->chapter_meta(src->ctx, i, &meta);
        if (err != IKB_OK) return err;
        s->chapter_uids[i] = meta.chapter_uid;
        s->prefix_bytes[i + 1u] = s->prefix_bytes[i] + meta.text_raw_size;
    }
    return IKB_OK;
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
