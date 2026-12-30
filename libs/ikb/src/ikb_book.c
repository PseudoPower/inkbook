#include "ikb/ikb_book.h"
#include "ikb_internal.h"

#define IKB_MERGE_COPY_BUF_SIZE 4096u

/* -------------------------------------------------------------------------
 * Wire decoding / encoding helpers (design.md §5.2–§5.6)
 * ------------------------------------------------------------------------- */
static void decode_ikb_header_wire(const uint8_t *buf, ikb_header_t *hdr) {
    hdr->version       = rd_u16_le(buf + 0x04u);
    hdr->flags         = rd_u16_le(buf + 0x06u);
    hdr->chapter_count = rd_u32_le(buf + 0x08u);
    hdr->toc_count     = rd_u32_le(buf + 0x0Cu);
    hdr->file_size     = rd_u64_le(buf + 0x10u);
    hdr->meta_offset   = rd_u64_le(buf + 0x18u);
    hdr->meta_size     = rd_u32_le(buf + 0x20u);
    hdr->meta_crc32    = rd_u32_le(buf + 0x24u);
    hdr->cover_offset  = rd_u64_le(buf + 0x28u);
    hdr->cover_size    = rd_u32_le(buf + 0x30u);
    hdr->cover_crc32   = rd_u32_le(buf + 0x34u);
    hdr->toc_offset    = rd_u64_le(buf + 0x38u);
    hdr->toc_size      = rd_u32_le(buf + 0x40u);
    hdr->toc_crc32     = rd_u32_le(buf + 0x44u);
    hdr->index_offset  = rd_u64_le(buf + 0x48u);
    hdr->index_size    = rd_u32_le(buf + 0x50u);
    hdr->index_crc32   = rd_u32_le(buf + 0x54u);
    hdr->reserved      = rd_u32_le(buf + 0x58u);
    hdr->header_crc32  = rd_u32_le(buf + 0x5Cu);
}

static void encode_ikb_header_wire(uint8_t *buf, ikb_header_t *hdr) {
    buf[0] = 0x49u; /* 'I' */
    buf[1] = 0x4Bu; /* 'K' */
    buf[2] = 0x42u; /* 'B' */
    buf[3] = 0x31u; /* '1' */
    wr_u16_le(buf + 0x04u, hdr->version);
    wr_u16_le(buf + 0x06u, hdr->flags);
    wr_u32_le(buf + 0x08u, hdr->chapter_count);
    wr_u32_le(buf + 0x0Cu, hdr->toc_count);
    wr_u64_le(buf + 0x10u, hdr->file_size);
    wr_u64_le(buf + 0x18u, hdr->meta_offset);
    wr_u32_le(buf + 0x20u, hdr->meta_size);
    wr_u32_le(buf + 0x24u, hdr->meta_crc32);
    wr_u64_le(buf + 0x28u, hdr->cover_offset);
    wr_u32_le(buf + 0x30u, hdr->cover_size);
    wr_u32_le(buf + 0x34u, hdr->cover_crc32);
    wr_u64_le(buf + 0x38u, hdr->toc_offset);
    wr_u32_le(buf + 0x40u, hdr->toc_size);
    wr_u32_le(buf + 0x44u, hdr->toc_crc32);
    wr_u64_le(buf + 0x48u, hdr->index_offset);
    wr_u32_le(buf + 0x50u, hdr->index_size);
    wr_u32_le(buf + 0x54u, hdr->index_crc32);
    wr_u32_le(buf + 0x58u, 0u);
    hdr->header_crc32 = ikb_crc32(buf, IKB_HEADER_CRC_COVER_SIZE);
    wr_u32_le(buf + 0x5Cu, hdr->header_crc32);
}

static void decode_cover_hdr_wire(const uint8_t *buf, uint32_t cover_size, ikb_cover_hdr_t *out) {
    out->orig_w    = rd_u16_le(buf + 0x00u);
    out->orig_h    = rd_u16_le(buf + 0x02u);
    out->enc_w     = rd_u16_le(buf + 0x04u);
    out->enc_h     = rd_u16_le(buf + 0x06u);
    out->stride    = rd_u16_le(buf + 0x08u);
    out->pixel_fmt = buf[0x0Au];
    out->codec     = buf[0x0Bu];
    out->flags     = rd_u16_le(buf + 0x0Cu);
    out->reserved  = rd_u16_le(buf + 0x0Eu);
    out->data_size = cover_size - IKB_COVER_HEADER_SIZE;
}

static void encode_cover_hdr_wire(uint8_t *buf, const ikb_cover_input_t *in) {
    uint16_t orig_w = (in->orig_w == 0u) ? in->enc_w : in->orig_w;
    uint16_t orig_h = (in->orig_h == 0u) ? in->enc_h : in->orig_h;
    wr_u16_le(buf + 0x00u, orig_w);
    wr_u16_le(buf + 0x02u, orig_h);
    wr_u16_le(buf + 0x04u, in->enc_w);
    wr_u16_le(buf + 0x06u, in->enc_h);
    wr_u16_le(buf + 0x08u, in->stride);
    buf[0x0Au] = in->pixel_fmt;
    buf[0x0Bu] = in->codec;
    wr_u16_le(buf + 0x0Cu, (uint16_t)(in->flags & (IKB_IMG_FLAG_DITHERED | IKB_IMG_FLAG_TRANSPARENT_WHITE)));
    wr_u16_le(buf + 0x0Eu, 0u);
}

static void decode_toc_entry_wire(const uint8_t *buf, ikb_toc_entry_t *out) {
    out->chapter_index = rd_u32_le(buf + 0x00u);
    out->text_offset   = rd_u32_le(buf + 0x04u);
    out->title_offset  = rd_u32_le(buf + 0x08u);
    out->title_len     = rd_u16_le(buf + 0x0Cu);
    out->level         = buf[0x0Eu];
    out->flags         = buf[0x0Fu];
}

static void encode_toc_entry_wire(uint8_t *buf, const ikb_toc_input_t *in, uint32_t title_off) {
    wr_u32_le(buf + 0x00u, in->chapter_index);
    wr_u32_le(buf + 0x04u, in->text_offset);
    wr_u32_le(buf + 0x08u, title_off);
    wr_u16_le(buf + 0x0Cu, in->title_len);
    buf[0x0Eu] = in->level;
    buf[0x0Fu] = 0u;
}

static void decode_chapter_entry_wire(const uint8_t *buf, ikb_chapter_entry_t *out) {
    out->offset           = rd_u64_le(buf + 0x00u);
    out->size             = rd_u32_le(buf + 0x08u);
    out->chapter_uid      = rd_u32_le(buf + 0x0Cu);
    out->text_raw_size    = rd_u32_le(buf + 0x10u);
    out->char_count_utf16 = rd_u32_le(buf + 0x14u);
    out->image_count      = rd_u16_le(buf + 0x18u);
    out->flags            = rd_u16_le(buf + 0x1Au);
    out->meta_text_crc32  = rd_u32_le(buf + 0x1Cu);
}

static void encode_chapter_entry_wire(uint8_t *buf, const ikb_chapter_entry_t *in) {
    wr_u64_le(buf + 0x00u, in->offset);
    wr_u32_le(buf + 0x08u, in->size);
    wr_u32_le(buf + 0x0Cu, in->chapter_uid);
    wr_u32_le(buf + 0x10u, in->text_raw_size);
    wr_u32_le(buf + 0x14u, in->char_count_utf16);
    wr_u16_le(buf + 0x18u, in->image_count);
    wr_u16_le(buf + 0x1Au, in->flags);
    wr_u32_le(buf + 0x1Cu, in->meta_text_crc32);
}

/* -------------------------------------------------------------------------
 * Section overlap and invariant helpers
 * ------------------------------------------------------------------------- */
typedef struct {
    uint64_t start;
    uint64_t end;
} ikb_range_t;

static bool ranges_overlap(uint64_t a_start, uint64_t a_end, uint64_t b_start, uint64_t b_end) {
    return a_start < b_end && b_start < a_end;
}

static bool overlaps_book_sections(const ikb_header_t *hdr, uint64_t start, uint64_t end) {
    if (hdr->meta_size > 0u && ranges_overlap(start, end, hdr->meta_offset, hdr->meta_offset + hdr->meta_size)) {
        return true;
    }
    if (hdr->cover_size > 0u && ranges_overlap(start, end, hdr->cover_offset, hdr->cover_offset + hdr->cover_size)) {
        return true;
    }
    if (hdr->toc_size > 0u && ranges_overlap(start, end, hdr->toc_offset, hdr->toc_offset + hdr->toc_size)) {
        return true;
    }
    if (ranges_overlap(start, end, hdr->index_offset, hdr->index_offset + hdr->index_size)) {
        return true;
    }
    return false;
}

static bool validate_single_chapter_entry(const ikb_header_t *hdr, const ikb_chapter_entry_t *e) {
    if (e->offset == 0ull && e->size == 0u) {
        if (e->image_count != 0u || e->flags != 0u || e->meta_text_crc32 != 0u) {
            return false;
        }
        if ((hdr->flags & IKB_FLAG_HAS_MISSING_CHAPTERS) == 0u) {
            return false;
        }
        return true;
    }
    if ((e->offset == 0ull) != (e->size == 0u)) {
        return false; /* half-missing entry forbidden (§5.6) */
    }
    if (e->offset < IKB_HEADER_SIZE || (e->offset & 3ull) != 0ull) {
        return false;
    }
    if (e->size < IKC_HEADER_SIZE || (e->size & 3u) != 0u) {
        return false;
    }
    if (!ikb_range_in_bounds_u64(e->offset, (uint64_t)e->size, hdr->file_size)) {
        return false;
    }
    if (overlaps_book_sections(hdr, e->offset, e->offset + (uint64_t)e->size)) {
        return false;
    }
    if (((e->flags & IKC_FLAG_HAS_IMAGES) != 0u) != (e->image_count > 0u)) {
        return false;
    }
    if (e->image_count == 0u && (e->flags & IKC_FLAG_HAS_MISSING_IMAGES) != 0u) {
        return false;
    }
    return true;
}

static ikb_err_t validate_cover_hdr_fields(const ikb_cover_hdr_t *c, uint32_t max_image_raw_bytes) {
    if (c->data_size == 0u || c->enc_w == 0u || c->enc_h == 0u) {
        return IKB_ERR_FORMAT;
    }
    if (c->pixel_fmt == (uint8_t)IKB_PIX_NONE) {
        return IKB_ERR_FORMAT;
    }
    if (c->pixel_fmt == (uint8_t)IKB_PIX_JPEG || c->pixel_fmt == (uint8_t)IKB_PIX_PNG) {
        if (c->stride != 0u || c->codec != (uint8_t)IKB_CODEC_RAW) {
            return IKB_ERR_FORMAT;
        }
        if (max_image_raw_bytes > 0u && c->data_size > max_image_raw_bytes) {
            return IKB_ERR_LIMIT;
        }
        return IKB_OK;
    }
    if (!ikb_pixel_fmt_is_native((ikb_pixel_fmt_t)c->pixel_fmt)) {
        return IKB_ERR_FORMAT;
    }
    if (c->codec != (uint8_t)IKB_CODEC_RAW
        && c->codec != (uint8_t)IKB_CODEC_PACKBITS
        && c->codec != (uint8_t)IKB_CODEC_LZ4_RAW) {
        return IKB_ERR_FORMAT;
    }
    uint16_t expected_stride = 0u;
    if (ikb_pixel_calc_stride((ikb_pixel_fmt_t)c->pixel_fmt, c->enc_w, &expected_stride) != IKB_OK
        || c->stride != expected_stride) {
        return IKB_ERR_FORMAT;
    }
    uint64_t raw_size = (uint64_t)c->stride * (uint64_t)c->enc_h;
    if (raw_size == 0ull || raw_size > (uint64_t)UINT32_MAX) {
        return IKB_ERR_FORMAT;
    }
    if (max_image_raw_bytes > 0u && raw_size > (uint64_t)max_image_raw_bytes) {
        return IKB_ERR_LIMIT;
    }
    if (c->codec == (uint8_t)IKB_CODEC_RAW && (uint64_t)c->data_size != raw_size) {
        return IKB_ERR_FORMAT;
    }
    if (c->codec == (uint8_t)IKB_CODEC_LZ4_RAW && (raw_size < 13ull || (uint64_t)c->data_size >= raw_size)) {
        return IKB_ERR_FORMAT;
    }
    return IKB_OK;
}

static bool is_known_text_meta_tag(uint16_t tag) {
    return (tag >= (uint16_t)IKB_META_TITLE && tag <= (uint16_t)IKB_META_SOURCE_VER)
        || tag == (uint16_t)IKB_META_GENERATOR;
}

static bool is_single_value_known_tag(uint16_t tag) {
    return (tag >= (uint16_t)IKB_META_TITLE && tag <= (uint16_t)IKB_META_GENERATOR)
        && tag != (uint16_t)IKB_META_AUTHOR;
}

/* -------------------------------------------------------------------------
 * Level 1: ikb_open (design.md §5.2, §7.3)
 * ------------------------------------------------------------------------- */
ikb_err_t ikb_open(ikb_reader_t *r, const ikb_io_t *io, const ikb_limits_t *limits) {
    if (r == NULL || io == NULL || io->read_at == NULL || io->get_size == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    memset(r, 0, sizeof(*r));

    uint64_t actual_size = 0ull;
    ikb_err_t err = io->get_size(io->ctx, &actual_size);
    if (err != IKB_OK) {
        return err;
    }
    if (actual_size < IKB_HEADER_SIZE) {
        return IKB_ERR_FORMAT;
    }

    uint8_t buf[IKB_HEADER_SIZE];
    err = io->read_at(io->ctx, 0ull, buf, IKB_HEADER_SIZE);
    if (err != IKB_OK) {
        return err;
    }
    if (buf[0] != 0x49u || buf[1] != 0x4Bu || buf[2] != 0x42u || buf[3] != 0x31u) {
        return IKB_ERR_FORMAT;
    }

    uint32_t calc_crc = ikb_crc32(buf, IKB_HEADER_CRC_COVER_SIZE);
    uint32_t file_crc = rd_u32_le(buf + 0x5Cu);
    if (calc_crc != file_crc) {
        return IKB_ERR_CRC;
    }

    ikb_resolve_limits(limits, &r->limits);
    decode_ikb_header_wire(buf, &r->hdr);
    const ikb_header_t *hdr = &r->hdr;

    if (hdr->version != IKB_VERSION) {
        return IKB_ERR_UNSUPPORTED;
    }
    if ((hdr->flags & IKB_FLAG_INCOMPAT_MASK) != 0u) {
        return IKB_ERR_UNSUPPORTED;
    }
    if (hdr->file_size != actual_size || hdr->chapter_count == 0u) {
        return IKB_ERR_FORMAT;
    }

    /* Section bounds & flags consistency (§5.2) */
    ikb_range_t secs[4];
    uint32_t sec_cnt = 0u;

    /* 1. Metadata */
    if (hdr->meta_size == 0u) {
        if (hdr->meta_offset != 0ull || hdr->meta_crc32 != 0u) {
            return IKB_ERR_FORMAT;
        }
    } else {
        if (hdr->meta_offset < IKB_HEADER_SIZE || (hdr->meta_offset & 3ull) != 0ull
            || !ikb_range_in_bounds_u64(hdr->meta_offset, (uint64_t)hdr->meta_size, hdr->file_size)) {
            return IKB_ERR_FORMAT;
        }
        secs[sec_cnt].start = hdr->meta_offset;
        secs[sec_cnt].end   = hdr->meta_offset + (uint64_t)hdr->meta_size;
        sec_cnt++;
    }

    /* 2. Cover */
    bool has_cover = (hdr->flags & IKB_FLAG_HAS_COVER) != 0u;
    if (has_cover != (hdr->cover_offset != 0ull)) {
        return IKB_ERR_FORMAT;
    }
    if (has_cover) {
        if (hdr->cover_offset < IKB_HEADER_SIZE || (hdr->cover_offset & 3ull) != 0ull
            || hdr->cover_size <= IKB_COVER_HEADER_SIZE
            || !ikb_range_in_bounds_u64(hdr->cover_offset, (uint64_t)hdr->cover_size, hdr->file_size)) {
            return IKB_ERR_FORMAT;
        }
        secs[sec_cnt].start = hdr->cover_offset;
        secs[sec_cnt].end   = hdr->cover_offset + (uint64_t)hdr->cover_size;
        sec_cnt++;
    } else {
        if (hdr->cover_size != 0u || hdr->cover_crc32 != 0u) {
            return IKB_ERR_FORMAT;
        }
    }

    /* 3. TOC */
    bool has_toc = (hdr->flags & IKB_FLAG_HAS_TOC) != 0u;
    if (has_toc != (hdr->toc_count > 0u)) {
        return IKB_ERR_FORMAT;
    }
    if (has_toc) {
        uint64_t min_toc = (uint64_t)hdr->toc_count * (uint64_t)IKB_TOC_ENTRY_SIZE;
        if (hdr->toc_offset < IKB_HEADER_SIZE || (hdr->toc_offset & 3ull) != 0ull
            || (uint64_t)hdr->toc_size < min_toc
            || !ikb_range_in_bounds_u64(hdr->toc_offset, (uint64_t)hdr->toc_size, hdr->file_size)) {
            return IKB_ERR_FORMAT;
        }
        secs[sec_cnt].start = hdr->toc_offset;
        secs[sec_cnt].end   = hdr->toc_offset + (uint64_t)hdr->toc_size;
        sec_cnt++;
    } else {
        if (hdr->toc_offset != 0ull || hdr->toc_size != 0u || hdr->toc_crc32 != 0u) {
            return IKB_ERR_FORMAT;
        }
    }

    /* 4. Chapter Index */
    uint64_t expected_idx_size = (uint64_t)hdr->chapter_count * (uint64_t)IKB_INDEX_ENTRY_SIZE;
    if (expected_idx_size != (uint64_t)hdr->index_size
        || hdr->index_offset < IKB_HEADER_SIZE || (hdr->index_offset & 3ull) != 0ull
        || !ikb_range_in_bounds_u64(hdr->index_offset, (uint64_t)hdr->index_size, hdr->file_size)) {
        return IKB_ERR_FORMAT;
    }
    secs[sec_cnt].start = hdr->index_offset;
    secs[sec_cnt].end   = hdr->index_offset + (uint64_t)hdr->index_size;
    sec_cnt++;

    /* Verify non-overlap across all active header sections */
    for (uint32_t i = 0u; i < sec_cnt; i++) {
        for (uint32_t j = i + 1u; j < sec_cnt; j++) {
            if (ranges_overlap(secs[i].start, secs[i].end, secs[j].start, secs[j].end)) {
                return IKB_ERR_FORMAT;
            }
        }
    }

    /* Check soft limits after format verification (§6.1) */
    if (r->limits.max_chapters > 0u && hdr->chapter_count > r->limits.max_chapters) {
        return IKB_ERR_LIMIT;
    }
    if (r->limits.max_meta_bytes > 0u && hdr->meta_size > r->limits.max_meta_bytes) {
        return IKB_ERR_LIMIT;
    }
    if (r->limits.max_toc_bytes > 0u && hdr->toc_size > r->limits.max_toc_bytes) {
        return IKB_ERR_LIMIT;
    }

    r->io = *io;
    return IKB_OK;
}

/* -------------------------------------------------------------------------
 * Level 2: ikb_read_meta (buffered & zero-heap 2-pass 256 B streaming)
 * ------------------------------------------------------------------------- */
static ikb_err_t validate_meta_tlv_buf(const uint8_t *buf, uint32_t size) {
    uint32_t pos = 0u;
    while (pos < size) {
        if (size - pos < 4u) {
            return IKB_ERR_FORMAT;
        }
        uint16_t tag = rd_u16_le(buf + pos);
        uint16_t len = rd_u16_le(buf + pos + 2u);
        pos += 4u;
        if (size - pos < (uint32_t)len) {
            return IKB_ERR_FORMAT;
        }
        if (tag == (uint16_t)IKB_META_CREATED_AT) {
            if (len != 8u) {
                return IKB_ERR_FORMAT;
            }
        } else if (is_known_text_meta_tag(tag)) {
            if (!ikb_utf8_is_valid(buf + pos, (size_t)len)) {
                return IKB_ERR_FORMAT;
            }
        }
        pos += (uint32_t)len;
    }
    return IKB_OK;
}

static ikb_err_t read_meta_buffered(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc,
                                    ikb_meta_cb cb, void *ctx) {
    uint8_t *buf = (uint8_t *)scratch_alloc->alloc(scratch_alloc->ctx, (size_t)r->hdr.meta_size);
    if (buf == NULL) {
        return IKB_ERR_NOMEM;
    }
    ikb_err_t err = r->io.read_at(r->io.ctx, r->hdr.meta_offset, buf, (size_t)r->hdr.meta_size);
    if (err != IKB_OK) {
        scratch_alloc->free(scratch_alloc->ctx, buf);
        return err;
    }
    if (ikb_crc32(buf, (size_t)r->hdr.meta_size) != r->hdr.meta_crc32) {
        scratch_alloc->free(scratch_alloc->ctx, buf);
        return IKB_ERR_CRC;
    }
    err = validate_meta_tlv_buf(buf, r->hdr.meta_size);
    if (err != IKB_OK) {
        scratch_alloc->free(scratch_alloc->ctx, buf);
        return err;
    }

    if (cb != NULL) {
        uint16_t seen_single_mask = 0u;
        uint32_t pos = 0u;
        while (pos < r->hdr.meta_size) {
            uint16_t tag = rd_u16_le(buf + pos);
            uint16_t len = rd_u16_le(buf + pos + 2u);
            pos += 4u;
            bool deliver = true;
            if (is_single_value_known_tag(tag)) {
                uint16_t bit = (uint16_t)(1u << tag);
                if ((seen_single_mask & bit) != 0u) {
                    deliver = false;
                } else {
                    seen_single_mask |= bit;
                }
            }
            if (deliver && !cb(tag, buf + pos, len, len, false, ctx)) {
                scratch_alloc->free(scratch_alloc->ctx, buf);
                return IKB_ERR_ABORTED;
            }
            pos += (uint32_t)len;
        }
    }
    scratch_alloc->free(scratch_alloc->ctx, buf);
    return IKB_OK;
}

static ikb_err_t read_meta_stream_verify(const ikb_reader_t *r) {
    uint8_t chunk[256];
    uint32_t crc = 0u;
    uint32_t rem = r->hdr.meta_size;
    uint64_t off = r->hdr.meta_offset;

    bool format_ok = true;
    uint8_t hdr_acc[4];
    uint8_t hdr_have = 0u;
    uint16_t cur_tag = 0u;
    uint32_t cur_val_rem = 0u;
    bool in_val = false;
    bool check_utf8 = false;
    ikb_utf8_stream_t u8st;
    ikb_utf8_stream_init(&u8st);

    while (rem > 0u) {
        size_t take = (rem > sizeof(chunk)) ? sizeof(chunk) : (size_t)rem;
        ikb_err_t err = r->io.read_at(r->io.ctx, off, chunk, take);
        if (err != IKB_OK) {
            return err;
        }
        crc = ikb_crc32_update(crc, chunk, take);
        off += (uint64_t)take;
        rem -= (uint32_t)take;

        size_t p = 0u;
        while (format_ok && p < take) {
            if (!in_val) {
                while (hdr_have < 4u && p < take) {
                    hdr_acc[hdr_have++] = chunk[p++];
                }
                if (hdr_have == 4u) {
                    cur_tag     = rd_u16_le(hdr_acc);
                    cur_val_rem = (uint32_t)rd_u16_le(hdr_acc + 2u);
                    hdr_have    = 0u;
                    if (cur_tag == (uint16_t)IKB_META_CREATED_AT && cur_val_rem != 8u) {
                        format_ok = false;
                        break;
                    }
                    check_utf8 = is_known_text_meta_tag(cur_tag);
                    ikb_utf8_stream_init(&u8st);
                    in_val = (cur_val_rem > 0u);
                }
            } else {
                size_t avail = take - p;
                size_t step  = ((uint32_t)avail > cur_val_rem) ? (size_t)cur_val_rem : avail;
                if (check_utf8 && !ikb_utf8_stream_feed(&u8st, chunk + p, step)) {
                    format_ok = false;
                    break;
                }
                p += step;
                cur_val_rem -= (uint32_t)step;
                if (cur_val_rem == 0u) {
                    if (check_utf8 && !ikb_utf8_stream_finish(&u8st)) {
                        format_ok = false;
                        break;
                    }
                    in_val = false;
                }
            }
        }
    }

    if (crc != r->hdr.meta_crc32) {
        return IKB_ERR_CRC;
    }
    if (!format_ok || hdr_have != 0u || in_val) {
        return IKB_ERR_FORMAT;
    }
    return IKB_OK;
}

static ikb_err_t read_meta_stream_deliver(const ikb_reader_t *r, ikb_meta_cb cb, void *ctx) {
    uint8_t chunk[256];
    uint16_t seen_single_mask = 0u;
    uint32_t pos = 0u;
    while (pos < r->hdr.meta_size) {
        uint8_t thdr[4];
        ikb_err_t err = r->io.read_at(r->io.ctx, r->hdr.meta_offset + (uint64_t)pos, thdr, 4u);
        if (err != IKB_OK) {
            return err;
        }
        uint16_t tag = rd_u16_le(thdr);
        uint16_t total_len = rd_u16_le(thdr + 2u);
        pos += 4u;

        bool deliver = true;
        if (is_single_value_known_tag(tag)) {
            uint16_t bit = (uint16_t)(1u << tag);
            if ((seen_single_mask & bit) != 0u) {
                deliver = false;
            } else {
                seen_single_mask |= bit;
            }
        }

        if (deliver) {
            uint16_t fetch = (total_len <= (uint16_t)sizeof(chunk)) ? total_len : (uint16_t)sizeof(chunk);
            if (fetch > 0u) {
                err = r->io.read_at(r->io.ctx, r->hdr.meta_offset + (uint64_t)pos, chunk, (size_t)fetch);
                if (err != IKB_OK) {
                    return err;
                }
            }
            bool truncated = (total_len > (uint16_t)sizeof(chunk));
            uint16_t slice_len = fetch;
            if (truncated && is_known_text_meta_tag(tag)) {
                slice_len = ikb_utf8_truncate_prefix(chunk, fetch);
            }
            if (!cb(tag, chunk, slice_len, total_len, truncated, ctx)) {
                return IKB_ERR_ABORTED;
            }
        }
        pos += (uint32_t)total_len;
    }
    return IKB_OK;
}

ikb_err_t ikb_read_meta(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc,
                        ikb_meta_cb cb, void *ctx) {
    if (r == NULL || r->io.read_at == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (r->hdr.meta_size == 0u) {
        return IKB_OK;
    }
    if (scratch_alloc != NULL && scratch_alloc->alloc != NULL && scratch_alloc->free != NULL) {
        return read_meta_buffered(r, scratch_alloc, cb, ctx);
    }
    ikb_err_t err = read_meta_stream_verify(r);
    if (err != IKB_OK || cb == NULL) {
        return err;
    }
    return read_meta_stream_deliver(r, cb, ctx);
}

/* -------------------------------------------------------------------------
 * Level 2: ikb_read_toc (buffered & zero-heap 2-pass 256 B streaming)
 * ------------------------------------------------------------------------- */
static ikb_err_t check_toc_target_chapter(const ikb_reader_t *r,
                                          uint32_t chapter_index, uint32_t text_offset,
                                          uint32_t *inout_cached_idx,
                                          ikb_chapter_entry_t *inout_cached_entry) {
    if (chapter_index >= r->hdr.chapter_count) {
        return IKB_ERR_FORMAT;
    }
    if (*inout_cached_idx != chapter_index) {
        ikb_err_t err = ikb_get_chapter_entry(r, chapter_index, inout_cached_entry);
        if (err != IKB_OK) {
            return err;
        }
        *inout_cached_idx = chapter_index;
    }
    if (ikb_chapter_entry_is_missing(inout_cached_entry)) {
        if (text_offset != 0u) {
            return IKB_ERR_FORMAT;
        }
    } else {
        if (text_offset > inout_cached_entry->text_raw_size) {
            return IKB_ERR_FORMAT;
        }
    }
    return IKB_OK;
}

static ikb_err_t read_toc_buffered(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc,
                                   ikb_toc_cb cb, void *ctx) {
    const uint32_t entries_bytes = r->hdr.toc_count * IKB_TOC_ENTRY_SIZE;
    const uint32_t pool_size     = r->hdr.toc_size - entries_bytes;

    uint8_t *buf = (uint8_t *)scratch_alloc->alloc(scratch_alloc->ctx, (size_t)r->hdr.toc_size);
    if (buf == NULL) {
        return IKB_ERR_NOMEM;
    }
    ikb_err_t err = r->io.read_at(r->io.ctx, r->hdr.toc_offset, buf, (size_t)r->hdr.toc_size);
    if (err != IKB_OK) {
        scratch_alloc->free(scratch_alloc->ctx, buf);
        return err;
    }
    if (ikb_crc32(buf, (size_t)r->hdr.toc_size) != r->hdr.toc_crc32) {
        scratch_alloc->free(scratch_alloc->ctx, buf);
        return IKB_ERR_CRC;
    }

    const uint8_t *pool = buf + entries_bytes;
    uint32_t cached_ch_idx = UINT32_MAX;
    ikb_chapter_entry_t cached_ch;
    memset(&cached_ch, 0, sizeof(cached_ch));

    for (uint32_t i = 0u; i < r->hdr.toc_count; i++) {
        ikb_toc_entry_t e;
        decode_toc_entry_wire(buf + (size_t)i * IKB_TOC_ENTRY_SIZE, &e);
        if (!ikb_range_in_bounds_u32(e.title_offset, (uint32_t)e.title_len, pool_size)
            || !ikb_utf8_is_valid(pool + e.title_offset, (size_t)e.title_len)) {
            scratch_alloc->free(scratch_alloc->ctx, buf);
            return IKB_ERR_FORMAT;
        }
        err = check_toc_target_chapter(r, e.chapter_index, e.text_offset, &cached_ch_idx, &cached_ch);
        if (err != IKB_OK) {
            scratch_alloc->free(scratch_alloc->ctx, buf);
            return err;
        }
    }

    if (cb != NULL) {
        for (uint32_t i = 0u; i < r->hdr.toc_count; i++) {
            ikb_toc_entry_t e;
            decode_toc_entry_wire(buf + (size_t)i * IKB_TOC_ENTRY_SIZE, &e);
            const char *title = (e.title_len > 0u) ? (const char *)(pool + e.title_offset) : "";
            if (!cb(i, &e, title, e.title_len, false, ctx)) {
                scratch_alloc->free(scratch_alloc->ctx, buf);
                return IKB_ERR_ABORTED;
            }
        }
    }
    scratch_alloc->free(scratch_alloc->ctx, buf);
    return IKB_OK;
}

static ikb_err_t read_toc_stream_verify(const ikb_reader_t *r) {
    const uint32_t entries_bytes = r->hdr.toc_count * IKB_TOC_ENTRY_SIZE;
    const uint32_t pool_size     = r->hdr.toc_size - entries_bytes;
    uint8_t chunk[256];

    uint32_t crc = 0u;
    uint32_t rem = r->hdr.toc_size;
    uint64_t off = r->hdr.toc_offset;
    while (rem > 0u) {
        size_t take = (rem > sizeof(chunk)) ? sizeof(chunk) : (size_t)rem;
        ikb_err_t err = r->io.read_at(r->io.ctx, off, chunk, take);
        if (err != IKB_OK) {
            return err;
        }
        crc = ikb_crc32_update(crc, chunk, take);
        off += (uint64_t)take;
        rem -= (uint32_t)take;
    }
    if (crc != r->hdr.toc_crc32) {
        return IKB_ERR_CRC;
    }

    const uint64_t pool_base = r->hdr.toc_offset + (uint64_t)entries_bytes;
    uint32_t cached_ch_idx = UINT32_MAX;
    ikb_chapter_entry_t cached_ch;
    memset(&cached_ch, 0, sizeof(cached_ch));

    for (uint32_t i = 0u; i < r->hdr.toc_count; i++) {
        uint8_t ewire[IKB_TOC_ENTRY_SIZE];
        ikb_err_t err = r->io.read_at(
            r->io.ctx, r->hdr.toc_offset + (uint64_t)i * IKB_TOC_ENTRY_SIZE, ewire, IKB_TOC_ENTRY_SIZE
        );
        if (err != IKB_OK) {
            return err;
        }
        ikb_toc_entry_t e;
        decode_toc_entry_wire(ewire, &e);
        if (!ikb_range_in_bounds_u32(e.title_offset, (uint32_t)e.title_len, pool_size)) {
            return IKB_ERR_FORMAT;
        }
        err = check_toc_target_chapter(r, e.chapter_index, e.text_offset, &cached_ch_idx, &cached_ch);
        if (err != IKB_OK) {
            return err;
        }

        ikb_utf8_stream_t u8st;
        ikb_utf8_stream_init(&u8st);
        uint32_t trem = (uint32_t)e.title_len;
        uint64_t toff = pool_base + (uint64_t)e.title_offset;
        while (trem > 0u) {
            size_t take = (trem > sizeof(chunk)) ? sizeof(chunk) : (size_t)trem;
            err = r->io.read_at(r->io.ctx, toff, chunk, take);
            if (err != IKB_OK) {
                return err;
            }
            if (!ikb_utf8_stream_feed(&u8st, chunk, take)) {
                return IKB_ERR_FORMAT;
            }
            toff += (uint64_t)take;
            trem -= (uint32_t)take;
        }
        if (!ikb_utf8_stream_finish(&u8st)) {
            return IKB_ERR_FORMAT;
        }
    }
    return IKB_OK;
}

static ikb_err_t read_toc_stream_deliver(const ikb_reader_t *r, ikb_toc_cb cb, void *ctx) {
    const uint64_t pool_base = r->hdr.toc_offset + (uint64_t)r->hdr.toc_count * IKB_TOC_ENTRY_SIZE;
    uint8_t chunk[256];

    for (uint32_t i = 0u; i < r->hdr.toc_count; i++) {
        uint8_t ewire[IKB_TOC_ENTRY_SIZE];
        ikb_err_t err = r->io.read_at(
            r->io.ctx, r->hdr.toc_offset + (uint64_t)i * IKB_TOC_ENTRY_SIZE, ewire, IKB_TOC_ENTRY_SIZE
        );
        if (err != IKB_OK) {
            return err;
        }
        ikb_toc_entry_t e;
        decode_toc_entry_wire(ewire, &e);

        uint16_t fetch = (e.title_len <= (uint16_t)sizeof(chunk)) ? e.title_len : (uint16_t)sizeof(chunk);
        if (fetch > 0u) {
            err = r->io.read_at(r->io.ctx, pool_base + (uint64_t)e.title_offset, chunk, (size_t)fetch);
            if (err != IKB_OK) {
                return err;
            }
        }
        bool truncated = (e.title_len > (uint16_t)sizeof(chunk));
        uint16_t slice_len = truncated ? ikb_utf8_truncate_prefix(chunk, fetch) : fetch;
        if (!cb(i, &e, (const char *)chunk, slice_len, truncated, ctx)) {
            return IKB_ERR_ABORTED;
        }
    }
    return IKB_OK;
}

ikb_err_t ikb_read_toc(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc,
                       ikb_toc_cb cb, void *ctx) {
    if (r == NULL || r->io.read_at == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (r->hdr.toc_count == 0u) {
        return IKB_OK;
    }
    if (scratch_alloc != NULL && scratch_alloc->alloc != NULL && scratch_alloc->free != NULL) {
        return read_toc_buffered(r, scratch_alloc, cb, ctx);
    }
    ikb_err_t err = read_toc_stream_verify(r);
    if (err != IKB_OK || cb == NULL) {
        return err;
    }
    return read_toc_stream_deliver(r, cb, ctx);
}

/* -------------------------------------------------------------------------
 * Level 2: Cover read & native decode (design.md §5.4, §7.3)
 * ------------------------------------------------------------------------- */
static ikb_err_t verify_and_parse_cover_hdr(const ikb_reader_t *r, ikb_cover_hdr_t *out_hdr) {
    if ((r->hdr.flags & IKB_FLAG_HAS_COVER) == 0u || r->hdr.cover_offset == 0ull) {
        return IKB_ERR_NOT_FOUND;
    }

    uint8_t chunk[256];
    uint8_t hdr_wire[IKB_COVER_HEADER_SIZE];
    uint32_t crc = 0u;
    uint32_t rem = r->hdr.cover_size;
    uint64_t off = r->hdr.cover_offset;
    bool got_hdr = false;

    while (rem > 0u) {
        size_t take = (rem > sizeof(chunk)) ? sizeof(chunk) : (size_t)rem;
        ikb_err_t err = r->io.read_at(r->io.ctx, off, chunk, take);
        if (err != IKB_OK) {
            return err;
        }
        if (!got_hdr) {
            /* cover_size > 16 is guaranteed by ikb_open */
            memcpy(hdr_wire, chunk, IKB_COVER_HEADER_SIZE);
            got_hdr = true;
        }
        crc = ikb_crc32_update(crc, chunk, take);
        off += (uint64_t)take;
        rem -= (uint32_t)take;
    }

    if (crc != r->hdr.cover_crc32) {
        return IKB_ERR_CRC;
    }

    decode_cover_hdr_wire(hdr_wire, r->hdr.cover_size, out_hdr);
    return validate_cover_hdr_fields(out_hdr, r->limits.max_image_raw_bytes);
}

ikb_err_t ikb_read_cover(const ikb_reader_t *r, ikb_cover_hdr_t *out_hdr,
                         void *out_blob, size_t out_cap) {
    if (r == NULL || r->io.read_at == NULL || out_hdr == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if ((r->hdr.flags & IKB_FLAG_HAS_COVER) == 0u || r->hdr.cover_offset == 0ull) {
        return IKB_ERR_NOT_FOUND;
    }

    if (out_blob == NULL && out_cap == 0u) {
        return verify_and_parse_cover_hdr(r, out_hdr);
    }

    uint32_t payload_len = r->hdr.cover_size - IKB_COVER_HEADER_SIZE;
    if (out_blob == NULL || out_cap < (size_t)payload_len) {
        return IKB_ERR_INVALID_ARG;
    }

    uint8_t hdr_wire[IKB_COVER_HEADER_SIZE];
    ikb_err_t err = r->io.read_at(r->io.ctx, r->hdr.cover_offset, hdr_wire, IKB_COVER_HEADER_SIZE);
    if (err != IKB_OK) {
        return err;
    }
    err = r->io.read_at(r->io.ctx, r->hdr.cover_offset + IKB_COVER_HEADER_SIZE, out_blob, (size_t)payload_len);
    if (err != IKB_OK) {
        return err;
    }

    uint32_t crc = ikb_crc32_update(0u, hdr_wire, IKB_COVER_HEADER_SIZE);
    crc = ikb_crc32_update(crc, out_blob, (size_t)payload_len);
    if (crc != r->hdr.cover_crc32) {
        return IKB_ERR_CRC;
    }

    decode_cover_hdr_wire(hdr_wire, r->hdr.cover_size, out_hdr);
    return validate_cover_hdr_fields(out_hdr, r->limits.max_image_raw_bytes);
}

ikb_err_t ikb_decode_cover(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc,
                           ikb_pixel_fmt_t target_fmt, ikb_dither_t dither,
                           ikb_cover_hdr_t *out_hdr, void *out_pixels, size_t out_cap) {
    if (r == NULL || r->io.read_at == NULL || out_pixels == NULL || !ikb_pixel_fmt_is_native(target_fmt)) {
        return IKB_ERR_INVALID_ARG;
    }

    ikb_cover_hdr_t chdr;
    ikb_err_t err = verify_and_parse_cover_hdr(r, &chdr);
    if (err != IKB_OK) {
        return err;
    }
    if (out_hdr != NULL) {
        *out_hdr = chdr;
    }
    if (chdr.pixel_fmt == (uint8_t)IKB_PIX_JPEG || chdr.pixel_fmt == (uint8_t)IKB_PIX_PNG) {
        return IKB_ERR_UNSUPPORTED;
    }

    uint32_t raw_size = (uint32_t)chdr.stride * (uint32_t)chdr.enc_h;
    return ikb_decode_native_blob_io(
        &r->io, r->hdr.cover_offset + IKB_COVER_HEADER_SIZE, chdr.data_size,
        chdr.enc_w, chdr.enc_h, chdr.stride,
        (ikb_pixel_fmt_t)chdr.pixel_fmt, (ikb_codec_t)chdr.codec, raw_size,
        scratch_alloc, target_fmt, dither, out_pixels, out_cap
    );
}

/* -------------------------------------------------------------------------
 * Level 2: Chapter Index verification & lookup (design.md §5.6, §7.3)
 * ------------------------------------------------------------------------- */
ikb_err_t ikb_verify_index(const ikb_reader_t *r) {
    return ikb_scan_index(r, NULL, NULL);
}

ikb_err_t ikb_scan_index(const ikb_reader_t *r, ikb_index_cb visit, void *ctx) {
    if (r == NULL || r->io.read_at == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    /* 256 B stack chunk = 8 * 32 B entries per read_at (< 512 B stack, zero heap) */
    uint8_t chunk[256];
    uint32_t crc = 0u;
    bool format_ok = true;
    bool any_missing = false;
    bool have_prev_embedded = false;
    uint64_t prev_end = 0ull;

    uint32_t idx = 0u;
    while (idx < r->hdr.chapter_count) {
        uint32_t batch = r->hdr.chapter_count - idx;
        if (batch > 8u) {
            batch = 8u;
        }
        size_t bytes = (size_t)batch * IKB_INDEX_ENTRY_SIZE;
        ikb_err_t err = r->io.read_at(
            r->io.ctx, r->hdr.index_offset + (uint64_t)idx * IKB_INDEX_ENTRY_SIZE, chunk, bytes
        );
        if (err != IKB_OK) {
            return err;
        }
        crc = ikb_crc32_update(crc, chunk, bytes);

        for (uint32_t k = 0u; k < batch && format_ok; k++) {
            ikb_chapter_entry_t e;
            decode_chapter_entry_wire(chunk + (size_t)k * IKB_INDEX_ENTRY_SIZE, &e);
            if (!validate_single_chapter_entry(&r->hdr, &e)) {
                format_ok = false;
                break;
            }
            if (ikb_chapter_entry_is_missing(&e)) {
                any_missing = true;
            } else {
                if (have_prev_embedded && e.offset < prev_end) {
                    format_ok = false;
                    break;
                }
                prev_end = e.offset + (uint64_t)e.size;
                have_prev_embedded = true;
            }
            if (visit != NULL) {
                visit(idx + k, &e, ctx);
            }
        }
        idx += batch;
    }

    if (crc != r->hdr.index_crc32) {
        return IKB_ERR_CRC;
    }
    if (!format_ok) {
        return IKB_ERR_FORMAT;
    }
    if (((r->hdr.flags & IKB_FLAG_HAS_MISSING_CHAPTERS) != 0u) != any_missing) {
        return IKB_ERR_FORMAT;
    }
    return IKB_OK;
}

/* Iterative O(n log n) heapsort on uint32_t array (zero recursion, zero <stdlib.h>) */
static void heapsort_u32(uint32_t *a, uint32_t n) {
    if (n < 2u) {
        return;
    }
    uint32_t start = n / 2u;
    uint32_t end   = n;
    while (end > 1u) {
        if (start > 0u) {
            start--;
        } else {
            end--;
            uint32_t tmp = a[end];
            a[end] = a[0];
            a[0]   = tmp;
        }
        uint32_t root = start;
        while (root * 2u + 1u < end) {
            uint32_t child = root * 2u + 1u;
            if (child + 1u < end && a[child] < a[child + 1u]) {
                child++;
            }
            if (a[root] < a[child]) {
                uint32_t tmp = a[root];
                a[root]  = a[child];
                a[child] = tmp;
                root = child;
            } else {
                break;
            }
        }
    }
}

ikb_err_t ikb_verify_index_uids(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc) {
    if (r == NULL || scratch_alloc == NULL || scratch_alloc->alloc == NULL || scratch_alloc->free == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    ikb_err_t err = ikb_verify_index(r);
    if (err != IKB_OK) {
        return err;
    }

    size_t alloc_bytes = 0u;
    if (!ikb_mul_size((size_t)r->hdr.chapter_count, sizeof(uint32_t), &alloc_bytes)) {
        return IKB_ERR_LIMIT;
    }
    uint32_t *uids = (uint32_t *)scratch_alloc->alloc(scratch_alloc->ctx, alloc_bytes);
    if (uids == NULL) {
        return IKB_ERR_NOMEM;
    }

    uint8_t chunk[256];
    uint32_t idx = 0u;
    while (idx < r->hdr.chapter_count) {
        uint32_t batch = r->hdr.chapter_count - idx;
        if (batch > 8u) {
            batch = 8u;
        }
        size_t bytes = (size_t)batch * IKB_INDEX_ENTRY_SIZE;
        err = r->io.read_at(r->io.ctx, r->hdr.index_offset + (uint64_t)idx * IKB_INDEX_ENTRY_SIZE, chunk, bytes);
        if (err != IKB_OK) {
            scratch_alloc->free(scratch_alloc->ctx, uids);
            return err;
        }
        for (uint32_t k = 0u; k < batch; k++) {
            uids[idx + k] = rd_u32_le(chunk + (size_t)k * IKB_INDEX_ENTRY_SIZE + 0x0Cu);
        }
        idx += batch;
    }

    heapsort_u32(uids, r->hdr.chapter_count);
    bool unique = true;
    for (uint32_t i = 1u; i < r->hdr.chapter_count; i++) {
        if (uids[i] == uids[i - 1u]) {
            unique = false;
            break;
        }
    }

    scratch_alloc->free(scratch_alloc->ctx, uids);
    return unique ? IKB_OK : IKB_ERR_FORMAT;
}

ikb_err_t ikb_get_chapter_entry(const ikb_reader_t *r, uint32_t index, ikb_chapter_entry_t *out) {
    if (r == NULL || r->io.read_at == NULL || out == NULL || index >= r->hdr.chapter_count) {
        return IKB_ERR_INVALID_ARG;
    }
    uint8_t wire[IKB_INDEX_ENTRY_SIZE];
    ikb_err_t err = r->io.read_at(
        r->io.ctx, r->hdr.index_offset + (uint64_t)index * IKB_INDEX_ENTRY_SIZE, wire, IKB_INDEX_ENTRY_SIZE
    );
    if (err != IKB_OK) {
        return err;
    }
    decode_chapter_entry_wire(wire, out);
    if (!validate_single_chapter_entry(&r->hdr, out)) {
        return IKB_ERR_FORMAT;
    }
    return IKB_OK;
}

ikb_err_t ikb_find_chapter_by_uid(const ikb_reader_t *r, uint32_t uid,
                                  uint32_t *out_index, ikb_chapter_entry_t *out) {
    if (r == NULL || r->io.read_at == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    uint8_t chunk[256];
    uint32_t idx = 0u;
    while (idx < r->hdr.chapter_count) {
        uint32_t batch = r->hdr.chapter_count - idx;
        if (batch > 8u) {
            batch = 8u;
        }
        size_t bytes = (size_t)batch * IKB_INDEX_ENTRY_SIZE;
        ikb_err_t err = r->io.read_at(
            r->io.ctx, r->hdr.index_offset + (uint64_t)idx * IKB_INDEX_ENTRY_SIZE, chunk, bytes
        );
        if (err != IKB_OK) {
            return err;
        }
        for (uint32_t k = 0u; k < batch; k++) {
            const uint8_t *p = chunk + (size_t)k * IKB_INDEX_ENTRY_SIZE;
            if (rd_u32_le(p + 0x0Cu) == uid) {
                ikb_chapter_entry_t entry;
                decode_chapter_entry_wire(p, &entry);
                if (!validate_single_chapter_entry(&r->hdr, &entry)) {
                    return IKB_ERR_FORMAT;
                }
                if (out_index != NULL) {
                    *out_index = idx + k;
                }
                if (out != NULL) {
                    *out = entry;
                }
                return IKB_OK;
            }
        }
        idx += batch;
    }
    return IKB_ERR_NOT_FOUND;
}

ikb_err_t ikb_open_chapter(const ikb_reader_t *r, uint32_t index, ikc_reader_t *out_ch) {
    if (r == NULL || out_ch == NULL || index >= r->hdr.chapter_count) {
        return IKB_ERR_INVALID_ARG;
    }

    ikb_chapter_entry_t entry;
    ikb_err_t err = ikb_get_chapter_entry(r, index, &entry);
    if (err != IKB_OK) {
        return err;
    }
    if (ikb_chapter_entry_is_missing(&entry)) {
        return IKB_ERR_NOT_FOUND;
    }

    err = ikc_open_slice(out_ch, &r->io, entry.offset, entry.size, &r->limits);
    if (err != IKB_OK) {
        return err;
    }

    /* §5.6: Verify ALL mirrored fields against embedded IKC1 Header */
    if (entry.size != out_ch->hdr.total_size
        || entry.chapter_uid != out_ch->hdr.chapter_uid
        || entry.text_raw_size != out_ch->hdr.text_raw_size
        || entry.char_count_utf16 != out_ch->hdr.char_count_utf16
        || entry.image_count != out_ch->hdr.image_count
        || entry.flags != out_ch->hdr.flags
        || entry.meta_text_crc32 != out_ch->hdr.meta_text_crc32) {
        memset(out_ch, 0, sizeof(*out_ch));
        return IKB_ERR_FORMAT;
    }

    return IKB_OK;
}

/* -------------------------------------------------------------------------
 * Metadata TLV construction helpers (design.md §5.3)
 * ------------------------------------------------------------------------- */
ikb_err_t ikb_meta_append_raw(uint8_t *buf, size_t cap, size_t *inout_len,
                              uint16_t tag, const void *val, uint16_t val_len) {
    if (inout_len == NULL || (val_len > 0u && val == NULL)) {
        return IKB_ERR_INVALID_ARG;
    }
    if (tag == (uint16_t)IKB_META_CREATED_AT && val_len != 8u) {
        return IKB_ERR_INVALID_ARG;
    }
    if (is_known_text_meta_tag(tag) && !ikb_utf8_is_valid((const uint8_t *)val, (size_t)val_len)) {
        return IKB_ERR_FORMAT;
    }

    size_t need = 4u + (size_t)val_len;
    size_t new_len = 0u;
    if (!ikb_add_size(*inout_len, need, &new_len)) {
        return IKB_ERR_LIMIT;
    }
    if (buf != NULL) {
        if (new_len > cap) {
            return IKB_ERR_LIMIT;
        }
        uint8_t *p = buf + *inout_len;
        wr_u16_le(p, tag);
        wr_u16_le(p + 2u, val_len);
        if (val_len > 0u) {
            memcpy(p + 4u, val, (size_t)val_len);
        }
    }
    *inout_len = new_len;
    return IKB_OK;
}

ikb_err_t ikb_meta_append_str(uint8_t *buf, size_t cap, size_t *inout_len,
                              uint16_t tag, const char *str, size_t str_len) {
    if (str_len > (size_t)UINT16_MAX) {
        return IKB_ERR_LIMIT;
    }
    if (str_len > 0u && str == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    return ikb_meta_append_raw(buf, cap, inout_len, tag, str, (uint16_t)str_len);
}

ikb_err_t ikb_meta_append_u64(uint8_t *buf, size_t cap, size_t *inout_len,
                              uint16_t tag, uint64_t val) {
    uint8_t tmp[8];
    wr_u64_le(tmp, val);
    return ikb_meta_append_raw(buf, cap, inout_len, tag, tmp, 8u);
}

/* -------------------------------------------------------------------------
 * Streaming zero-transcode .ikc -> .ikb merger (design.md §5.7, §7.3)
 * Stack usage: < 384 B; Heap: 4 KiB copy_buf + N * 32 B index_wire!
 * ------------------------------------------------------------------------- */
static ikb_err_t write_zero_pad4(const ikb_io_t *dst, uint64_t *inout_off) {
    static const uint8_t k_zeros[4] = { 0u, 0u, 0u, 0u };
    uint64_t aligned = 0ull;
    if (!ikb_align4_u64(*inout_off, &aligned)) {
        return IKB_ERR_LIMIT;
    }
    size_t pad = (size_t)(aligned - *inout_off);
    if (pad > 0u) {
        ikb_err_t err = dst->write_at(dst->ctx, *inout_off, k_zeros, pad);
        if (err != IKB_OK) {
            return err;
        }
        *inout_off = aligned;
    }
    return IKB_OK;
}

ikb_err_t ikb_merge_begin(ikb_merger_t *m, const ikb_io_t *dst,
                          const ikb_book_meta_buf_t *meta,
                          const ikb_cover_input_t *cover,
                          const ikb_toc_input_t *toc, uint32_t toc_count,
                          uint32_t expected_chapters, const ikb_alloc_t *alloc) {
    if (m == NULL || dst == NULL || dst->write_at == NULL
        || alloc == NULL || alloc->alloc == NULL || alloc->free == NULL
        || expected_chapters == 0u) {
        return IKB_ERR_INVALID_ARG;
    }
    memset(m, 0, sizeof(*m));

    if (meta != NULL) {
        if (meta->size > 0u && meta->data == NULL) {
            return IKB_ERR_INVALID_ARG;
        }
        if ((meta->book_flags & ~(IKB_FLAG_PAGE_IMAGES | IKB_FLAG_VERTICAL_RTL)) != 0u) {
            return IKB_ERR_INVALID_ARG;
        }
        if (meta->size > 0u) {
            ikb_err_t err = validate_meta_tlv_buf(meta->data, meta->size);
            if (err != IKB_OK) {
                return err;
            }
        }
    }

    if (cover != NULL) {
        if (cover->data == NULL || cover->data_size == 0u
            || cover->data_size > UINT32_MAX - IKB_COVER_HEADER_SIZE) {
            return IKB_ERR_INVALID_ARG;
        }
        if ((cover->flags & ~(IKB_IMG_FLAG_DITHERED | IKB_IMG_FLAG_TRANSPARENT_WHITE)) != 0u) {
            return IKB_ERR_INVALID_ARG;
        }
        ikb_cover_hdr_t chdr;
        memset(&chdr, 0, sizeof(chdr));
        chdr.orig_w    = cover->orig_w;
        chdr.orig_h    = cover->orig_h;
        chdr.enc_w     = cover->enc_w;
        chdr.enc_h     = cover->enc_h;
        chdr.stride    = cover->stride;
        chdr.pixel_fmt = cover->pixel_fmt;
        chdr.codec     = cover->codec;
        chdr.flags     = cover->flags;
        chdr.data_size = cover->data_size;
        ikb_err_t err = validate_cover_hdr_fields(&chdr, 0u);
        if (err != IKB_OK) {
            return err;
        }
    }

    if (toc_count > 0u && toc == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    uint64_t toc_pool_bytes = 0ull;
    for (uint32_t i = 0u; i < toc_count; i++) {
        if (toc[i].chapter_index >= expected_chapters) {
            return IKB_ERR_FORMAT;
        }
        if (toc[i].title_len > 0u && toc[i].title == NULL) {
            return IKB_ERR_INVALID_ARG;
        }
        if (!ikb_utf8_is_valid((const uint8_t *)toc[i].title, (size_t)toc[i].title_len)) {
            return IKB_ERR_FORMAT;
        }
        toc_pool_bytes += (uint64_t)toc[i].title_len;
    }
    uint64_t toc_total_u64 = (uint64_t)toc_count * IKB_TOC_ENTRY_SIZE + toc_pool_bytes;
    if (toc_total_u64 > (uint64_t)UINT32_MAX) {
        return IKB_ERR_LIMIT;
    }

    uint64_t index_bytes_u64 = (uint64_t)expected_chapters * IKB_INDEX_ENTRY_SIZE;
    if (index_bytes_u64 > (uint64_t)UINT32_MAX || index_bytes_u64 > (uint64_t)SIZE_MAX) {
        return IKB_ERR_LIMIT;
    }

    m->dst               = *dst;
    m->alloc             = *alloc;
    m->expected_chapters = expected_chapters;
    m->toc_count         = toc_count;
    m->book_flags        = (meta != NULL) ? (uint16_t)(meta->book_flags & (IKB_FLAG_PAGE_IMAGES | IKB_FLAG_VERTICAL_RTL)) : 0u;
    m->index_size        = (uint32_t)index_bytes_u64;

    m->copy_buf = (uint8_t *)alloc->alloc(alloc->ctx, IKB_MERGE_COPY_BUF_SIZE);
    if (m->copy_buf == NULL) {
        return IKB_ERR_NOMEM;
    }
    m->index_wire = (uint8_t *)alloc->alloc(alloc->ctx, (size_t)index_bytes_u64);
    if (m->index_wire == NULL) {
        alloc->free(alloc->ctx, m->copy_buf);
        memset(m, 0, sizeof(*m));
        return IKB_ERR_NOMEM;
    }
    memset(m->index_wire, 0, (size_t)index_bytes_u64);
    m->active = true;

    /* Record per-chapter max TOC text_offset inside the not-yet-written slots of index_wire
     * so we can validate TOC text_offset <= text_raw_size (and == 0 for missing chapters)
     * in O(1) with ZERO extra memory! */
    for (uint32_t i = 0u; i < toc_count; i++) {
        uint8_t *slot = m->index_wire + (size_t)toc[i].chapter_index * IKB_INDEX_ENTRY_SIZE;
        uint32_t cur_max = rd_u32_le(slot);
        if (toc[i].text_offset > cur_max) {
            wr_u32_le(slot, toc[i].text_offset);
        }
        if (toc[i].text_offset > 0u) {
            slot[4] = 1u; /* has_nonzero_toc_offset */
        }
    }

    /* Step 1: Write 96 B placeholder IKB1 Header */
    memset(m->copy_buf, 0, IKB_HEADER_SIZE);
    ikb_err_t err = m->dst.write_at(m->dst.ctx, 0ull, m->copy_buf, IKB_HEADER_SIZE);
    if (err != IKB_OK) {
        ikb_merge_abort(m);
        return err;
    }
    m->write_offset = IKB_HEADER_SIZE;

    /* Step 2: Write Metadata TLV section */
    if (meta != NULL && meta->size > 0u) {
        m->meta_offset = m->write_offset;
        m->meta_size   = meta->size;
        m->meta_crc32  = ikb_crc32(meta->data, (size_t)meta->size);
        err = m->dst.write_at(m->dst.ctx, m->meta_offset, meta->data, (size_t)meta->size);
        if (err != IKB_OK) {
            ikb_merge_abort(m);
            return err;
        }
        m->write_offset += (uint64_t)meta->size;
        err = write_zero_pad4(&m->dst, &m->write_offset);
        if (err != IKB_OK) {
            ikb_merge_abort(m);
            return err;
        }
    }

    /* Step 3: Write Cover section */
    if (cover != NULL) {
        uint8_t chdr_wire[IKB_COVER_HEADER_SIZE];
        encode_cover_hdr_wire(chdr_wire, cover);

        m->cover_offset = m->write_offset;
        m->cover_size   = IKB_COVER_HEADER_SIZE + cover->data_size;
        uint32_t crc = ikb_crc32_update(0u, chdr_wire, IKB_COVER_HEADER_SIZE);
        crc = ikb_crc32_update(crc, cover->data, (size_t)cover->data_size);
        m->cover_crc32 = crc;

        err = m->dst.write_at(m->dst.ctx, m->cover_offset, chdr_wire, IKB_COVER_HEADER_SIZE);
        if (err == IKB_OK) {
            err = m->dst.write_at(
                m->dst.ctx, m->cover_offset + IKB_COVER_HEADER_SIZE, cover->data, (size_t)cover->data_size
            );
        }
        if (err != IKB_OK) {
            ikb_merge_abort(m);
            return err;
        }
        m->write_offset += (uint64_t)m->cover_size;
        err = write_zero_pad4(&m->dst, &m->write_offset);
        if (err != IKB_OK) {
            ikb_merge_abort(m);
            return err;
        }
    }

    /* Step 4: Write TOC Entries + TOC StringPool */
    if (toc_count > 0u) {
        m->toc_offset = m->write_offset;
        m->toc_size   = (uint32_t)toc_total_u64;

        uint32_t title_cursor = 0u;
        uint32_t toc_crc = 0u;
        uint64_t entry_off = m->toc_offset;

        for (uint32_t i = 0u; i < toc_count; i++) {
            uint8_t ewire[IKB_TOC_ENTRY_SIZE];
            uint32_t toff = (toc[i].title_len > 0u) ? title_cursor : 0u;
            encode_toc_entry_wire(ewire, &toc[i], toff);
            err = m->dst.write_at(m->dst.ctx, entry_off, ewire, IKB_TOC_ENTRY_SIZE);
            if (err != IKB_OK) {
                ikb_merge_abort(m);
                return err;
            }
            toc_crc = ikb_crc32_update(toc_crc, ewire, IKB_TOC_ENTRY_SIZE);
            entry_off += IKB_TOC_ENTRY_SIZE;
            title_cursor += (uint32_t)toc[i].title_len;
        }

        uint64_t pool_off = entry_off;
        for (uint32_t i = 0u; i < toc_count; i++) {
            if (toc[i].title_len > 0u) {
                err = m->dst.write_at(m->dst.ctx, pool_off, toc[i].title, (size_t)toc[i].title_len);
                if (err != IKB_OK) {
                    ikb_merge_abort(m);
                    return err;
                }
                toc_crc = ikb_crc32_update(toc_crc, toc[i].title, (size_t)toc[i].title_len);
                pool_off += (uint64_t)toc[i].title_len;
            }
        }

        m->toc_crc32 = toc_crc;
        m->write_offset += (uint64_t)m->toc_size;
        err = write_zero_pad4(&m->dst, &m->write_offset);
        if (err != IKB_OK) {
            ikb_merge_abort(m);
            return err;
        }
    }

    /* Step 5: Write zero placeholder for Chapter Index */
    m->index_offset = m->write_offset;
    memset(m->copy_buf, 0, IKB_MERGE_COPY_BUF_SIZE);
    uint32_t rem = m->index_size;
    uint64_t off = m->index_offset;
    while (rem > 0u) {
        size_t take = (rem > IKB_MERGE_COPY_BUF_SIZE) ? IKB_MERGE_COPY_BUF_SIZE : (size_t)rem;
        err = m->dst.write_at(m->dst.ctx, off, m->copy_buf, take);
        if (err != IKB_OK) {
            ikb_merge_abort(m);
            return err;
        }
        off += (uint64_t)take;
        rem -= (uint32_t)take;
    }
    m->write_offset += (uint64_t)m->index_size;
    return IKB_OK;
}

static bool merger_uid_exists(const ikb_merger_t *m, uint32_t uid) {
    for (uint32_t i = 0u; i < m->added_chapters; i++) {
        uint32_t prev_uid = rd_u32_le(m->index_wire + (size_t)i * IKB_INDEX_ENTRY_SIZE + 0x0Cu);
        if (prev_uid == uid) {
            return true;
        }
    }
    return false;
}

static ikb_err_t verify_ikc_source_images(const ikc_reader_t *ch, uint8_t *copy_buf) {
    uint64_t imgs_off = (uint64_t)IKC_HEADER_SIZE
                      + (uint64_t)ch->hdr.span_count * IKC_SPAN_ENTRY_SIZE
                      + (uint64_t)ch->hdr.footnote_count * IKC_FOOTNOTE_ENTRY_SIZE;
    uint64_t expected_blob_off = (uint64_t)ch->hdr.meta_text_size;
    bool any_missing = false;

    for (uint16_t i = 0u; i < ch->hdr.image_count; i++) {
        uint8_t iwire[IKC_IMAGE_ENTRY_SIZE];
        ikb_err_t err = ch->io.read_at(
            ch->io.ctx, ch->base_offset + imgs_off + (uint64_t)i * IKC_IMAGE_ENTRY_SIZE,
            iwire, IKC_IMAGE_ENTRY_SIZE
        );
        if (err != IKB_OK) {
            return err;
        }
        uint8_t fmt          = iwire[0x0Eu];
        uint16_t flags       = rd_u16_le(iwire + 0x10u);
        uint32_t data_offset = rd_u32_le(iwire + 0x18u);
        uint32_t data_size   = rd_u32_le(iwire + 0x1Cu);
        uint32_t data_crc32  = rd_u32_le(iwire + 0x24u);

        if ((flags & IKB_IMG_FLAG_SOURCE_MISSING) != 0u) {
            if (fmt != (uint8_t)IKB_PIX_NONE) {
                return IKB_ERR_FORMAT;
            }
            any_missing = true;
        }

        if (fmt == (uint8_t)IKB_PIX_NONE) {
            if (data_offset != 0u || data_size != 0u || data_crc32 != 0u) {
                return IKB_ERR_FORMAT;
            }
            continue;
        }

        if (data_size == 0u || (uint64_t)data_offset != expected_blob_off) {
            return IKB_ERR_FORMAT;
        }
        if (!ikb_range_in_bounds_u64(expected_blob_off, (uint64_t)data_size, (uint64_t)ch->hdr.total_size)) {
            return IKB_ERR_FORMAT;
        }

        uint32_t crc = 0u;
        uint32_t rem = data_size;
        uint64_t off = ch->base_offset + (uint64_t)data_offset;
        while (rem > 0u) {
            size_t take = (rem > IKB_MERGE_COPY_BUF_SIZE) ? IKB_MERGE_COPY_BUF_SIZE : (size_t)rem;
            err = ch->io.read_at(ch->io.ctx, off, copy_buf, take);
            if (err != IKB_OK) {
                return err;
            }
            crc = ikb_crc32_update(crc, copy_buf, take);
            off += (uint64_t)take;
            rem -= (uint32_t)take;
        }
        if (crc != data_crc32) {
            return IKB_ERR_CRC;
        }

        uint64_t next_blob = 0ull;
        if (!ikb_align4_u64(expected_blob_off + (uint64_t)data_size, &next_blob)
            || next_blob > (uint64_t)ch->hdr.total_size) {
            return IKB_ERR_FORMAT;
        }
        size_t pad = (size_t)(next_blob - (expected_blob_off + (uint64_t)data_size));
        if (pad > 0u) {
            uint8_t pad_bytes[4];
            err = ch->io.read_at(ch->io.ctx, off, pad_bytes, pad);
            if (err != IKB_OK) {
                return err;
            }
            for (size_t p = 0u; p < pad; p++) {
                if (pad_bytes[p] != 0u) {
                    return IKB_ERR_FORMAT;
                }
            }
        }
        expected_blob_off = next_blob;
    }

    if (expected_blob_off != (uint64_t)ch->hdr.total_size) {
        return IKB_ERR_FORMAT;
    }
    if (((ch->hdr.flags & IKC_FLAG_HAS_MISSING_IMAGES) != 0u) != any_missing) {
        return IKB_ERR_FORMAT;
    }
    return IKB_OK;
}

ikb_err_t ikb_merge_add_ikc(ikb_merger_t *m, const ikb_io_t *ikc_src, bool verify_images) {
    if (m == NULL || !m->active || ikc_src == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if (m->added_chapters >= m->expected_chapters) {
        return IKB_ERR_INVALID_ARG;
    }

    ikb_limits_t unlim;
    memset(&unlim, 0, sizeof(unlim));
    ikc_reader_t ch;
    ikb_err_t err = ikc_open(&ch, ikc_src, &unlim);
    if (err != IKB_OK) {
        return err;
    }

    /* Enforce book-wide unique chapter_uid on write (§4.2, §5.6) */
    if (merger_uid_exists(m, ch.hdr.chapter_uid)) {
        return IKB_ERR_FORMAT;
    }

    /* Check stashed max TOC text_offset for this chapter */
    uint8_t *slot = m->index_wire + (size_t)m->added_chapters * IKB_INDEX_ENTRY_SIZE;
    uint32_t max_toc_off = rd_u32_le(slot);
    if (max_toc_off > ch.hdr.text_raw_size) {
        return IKB_ERR_FORMAT;
    }

    if (verify_images && ch.hdr.image_count > 0u) {
        err = verify_ikc_source_images(&ch, m->copy_buf);
        if (err != IKB_OK) {
            return err;
        }
    }

    /* Also check StringPool & Text zero padding bytes inside ikc_src */
    if (ch.hdr.str_pool_size > 0u) {
        uint32_t pool_end_raw = ch.hdr.str_pool_offset + ch.hdr.str_pool_size;
        uint32_t pool_pad = ch.hdr.text_offset - pool_end_raw;
        if (pool_pad > 0u) {
            uint8_t pad[4];
            err = ikc_src->read_at(ikc_src->ctx, (uint64_t)pool_end_raw, pad, (size_t)pool_pad);
            if (err != IKB_OK) {
                return err;
            }
            for (uint32_t p = 0u; p < pool_pad; p++) {
                if (pad[p] != 0u) {
                    return IKB_ERR_FORMAT;
                }
            }
        }
    }
    {
        uint32_t text_end_raw = ch.hdr.text_offset + ch.hdr.text_disk_size;
        uint32_t text_pad = ch.hdr.meta_text_size - text_end_raw;
        if (text_pad > 0u) {
            uint8_t pad[4];
            err = ikc_src->read_at(ikc_src->ctx, (uint64_t)text_end_raw, pad, (size_t)text_pad);
            if (err != IKB_OK) {
                return err;
            }
            for (uint32_t p = 0u; p < text_pad; p++) {
                if (pad[p] != 0u) {
                    return IKB_ERR_FORMAT;
                }
            }
        }
    }

    /* Stream-copy entire IKC1 block verbatim via 4 KiB buffer while verifying meta_text_crc32 */
    const uint64_t dst_ch_offset = m->write_offset;
    uint32_t meta_crc = 0u;
    uint32_t copied = 0u;
    while (copied < ch.hdr.total_size) {
        uint32_t rem = ch.hdr.total_size - copied;
        size_t take = (rem > IKB_MERGE_COPY_BUF_SIZE) ? IKB_MERGE_COPY_BUF_SIZE : (size_t)rem;
        err = ikc_src->read_at(ikc_src->ctx, (uint64_t)copied, m->copy_buf, take);
        if (err != IKB_OK) {
            return err;
        }

        /* Overlap of [copied, copied + take) with [0x40, meta_text_size) */
        uint32_t seg_start = copied;
        uint32_t seg_end   = copied + (uint32_t)take;
        if (seg_end > IKC_HEADER_SIZE && seg_start < ch.hdr.meta_text_size) {
            uint32_t c0 = (seg_start < IKC_HEADER_SIZE) ? IKC_HEADER_SIZE : seg_start;
            uint32_t c1 = (seg_end > ch.hdr.meta_text_size) ? ch.hdr.meta_text_size : seg_end;
            meta_crc = ikb_crc32_update(meta_crc, m->copy_buf + (c0 - seg_start), (size_t)(c1 - c0));
        }

        err = m->dst.write_at(m->dst.ctx, dst_ch_offset + (uint64_t)copied, m->copy_buf, take);
        if (err != IKB_OK) {
            return err;
        }
        copied += (uint32_t)take;
    }

    if (meta_crc != ch.hdr.meta_text_crc32) {
        return IKB_ERR_CRC;
    }

    ikb_chapter_entry_t entry;
    entry.offset           = dst_ch_offset;
    entry.size             = ch.hdr.total_size;
    entry.chapter_uid      = ch.hdr.chapter_uid;
    entry.text_raw_size    = ch.hdr.text_raw_size;
    entry.char_count_utf16 = ch.hdr.char_count_utf16;
    entry.image_count      = ch.hdr.image_count;
    entry.flags            = ch.hdr.flags;
    entry.meta_text_crc32  = ch.hdr.meta_text_crc32;

    encode_chapter_entry_wire(slot, &entry);
    m->write_offset += (uint64_t)ch.hdr.total_size;
    m->added_chapters++;
    return IKB_OK;
}

ikb_err_t ikb_merge_add_missing(ikb_merger_t *m, uint32_t chapter_uid,
                                uint32_t expected_text_raw_size) {
    if (m == NULL || !m->active) {
        return IKB_ERR_INVALID_ARG;
    }
    if (m->added_chapters >= m->expected_chapters) {
        return IKB_ERR_INVALID_ARG;
    }
    if (merger_uid_exists(m, chapter_uid)) {
        return IKB_ERR_FORMAT;
    }

    uint8_t *slot = m->index_wire + (size_t)m->added_chapters * IKB_INDEX_ENTRY_SIZE;
    if (slot[4] != 0u) {
        /* §5.5: TOC entry pointing to missing chapter had non-zero text_offset */
        return IKB_ERR_FORMAT;
    }

    ikb_chapter_entry_t entry;
    memset(&entry, 0, sizeof(entry));
    entry.chapter_uid   = chapter_uid;
    entry.text_raw_size = expected_text_raw_size;

    encode_chapter_entry_wire(slot, &entry);
    m->has_missing = true;
    m->added_chapters++;
    return IKB_OK;
}

ikb_err_t ikb_merge_finish(ikb_merger_t *m) {
    if (m == NULL || !m->active) {
        return IKB_ERR_INVALID_ARG;
    }
    if (m->added_chapters != m->expected_chapters) {
        return IKB_ERR_FORMAT;
    }

    uint32_t index_crc32 = ikb_crc32(m->index_wire, (size_t)m->index_size);
    ikb_err_t err = m->dst.write_at(m->dst.ctx, m->index_offset, m->index_wire, (size_t)m->index_size);
    if (err != IKB_OK) {
        ikb_merge_abort(m);
        return err;
    }

    uint16_t flags = m->book_flags;
    if (m->cover_offset != 0ull) flags |= IKB_FLAG_HAS_COVER;
    if (m->toc_count > 0u)       flags |= IKB_FLAG_HAS_TOC;
    if (m->has_missing)          flags |= IKB_FLAG_HAS_MISSING_CHAPTERS;

    ikb_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.version       = IKB_VERSION;
    hdr.flags         = flags;
    hdr.chapter_count = m->expected_chapters;
    hdr.toc_count     = m->toc_count;
    hdr.file_size     = m->write_offset;
    hdr.meta_offset   = m->meta_offset;
    hdr.meta_size     = m->meta_size;
    hdr.meta_crc32    = m->meta_crc32;
    hdr.cover_offset  = m->cover_offset;
    hdr.cover_size    = m->cover_size;
    hdr.cover_crc32   = m->cover_crc32;
    hdr.toc_offset    = m->toc_offset;
    hdr.toc_size      = m->toc_size;
    hdr.toc_crc32     = m->toc_crc32;
    hdr.index_offset  = m->index_offset;
    hdr.index_size    = m->index_size;
    hdr.index_crc32   = index_crc32;

    uint8_t hdr_wire[IKB_HEADER_SIZE];
    encode_ikb_header_wire(hdr_wire, &hdr);
    err = m->dst.write_at(m->dst.ctx, 0ull, hdr_wire, IKB_HEADER_SIZE);
    if (err != IKB_OK) {
        ikb_merge_abort(m);
        return err;
    }

    if (m->dst.sync != NULL) {
        err = m->dst.sync(m->dst.ctx);
        if (err != IKB_OK) {
            ikb_merge_abort(m);
            return err;
        }
    }

    ikb_merge_abort(m);
    return IKB_OK;
}

void ikb_merge_abort(ikb_merger_t *m) {
    if (m == NULL) {
        return;
    }
    if (m->alloc.free != NULL) {
        if (m->copy_buf != NULL) {
            m->alloc.free(m->alloc.ctx, m->copy_buf);
        }
        if (m->index_wire != NULL) {
            m->alloc.free(m->alloc.ctx, m->index_wire);
        }
    }
    memset(m, 0, sizeof(*m));
}
