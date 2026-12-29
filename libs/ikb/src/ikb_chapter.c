#include "ikb/ikb_chapter.h"
#include "ikb_internal.h"

/* -------------------------------------------------------------------------
 * Wire decoding / encoding helpers (explicit shift, zero struct casts)
 * ------------------------------------------------------------------------- */
static void decode_span_wire(const uint8_t *p, ikb_span_t *out) {
    out->text_offset = rd_u32_le(p + 0x00u);
    out->length      = rd_u32_le(p + 0x04u);
    out->kind        = p[0x08u];
    out->arg         = p[0x09u];
    out->flags       = rd_u16_le(p + 0x0Au);
}

static void encode_span_wire(uint8_t *p, const ikb_span_t *in) {
    wr_u32_le(p + 0x00u, in->text_offset);
    wr_u32_le(p + 0x04u, in->length);
    p[0x08u] = in->kind;
    p[0x09u] = in->arg;
    wr_u16_le(p + 0x0Au, 0u); /* reserved: write 0 */
}

static void decode_footnote_wire(const uint8_t *p, ikb_footnote_t *out) {
    out->text_offset = rd_u32_le(p + 0x00u);
    out->str_offset  = rd_u32_le(p + 0x04u);
    out->str_len     = rd_u16_le(p + 0x08u);
    out->flags       = rd_u16_le(p + 0x0Au);
}

static void encode_footnote_wire(uint8_t *p, uint32_t text_offset,
                                 uint32_t str_offset, uint16_t str_len) {
    wr_u32_le(p + 0x00u, text_offset);
    wr_u32_le(p + 0x04u, str_offset);
    wr_u16_le(p + 0x08u, str_len);
    wr_u16_le(p + 0x0Au, 0u); /* reserved: write 0 */
}

static void decode_image_wire(const uint8_t *p, ikb_image_info_t *out) {
    out->text_offset = rd_u32_le(p + 0x00u);
    out->orig_w      = rd_u16_le(p + 0x04u);
    out->orig_h      = rd_u16_le(p + 0x06u);
    out->enc_w       = rd_u16_le(p + 0x08u);
    out->enc_h       = rd_u16_le(p + 0x0Au);
    out->stride      = rd_u16_le(p + 0x0Cu);
    out->pixel_fmt   = p[0x0Eu];
    out->codec       = p[0x0Fu];
    out->flags       = rd_u16_le(p + 0x10u);
    out->alt_len     = rd_u16_le(p + 0x12u);
    out->alt_offset  = rd_u32_le(p + 0x14u);
    out->data_offset = rd_u32_le(p + 0x18u);
    out->data_size   = rd_u32_le(p + 0x1Cu);
    out->raw_size    = rd_u32_le(p + 0x20u);
    out->data_crc32  = rd_u32_le(p + 0x24u);
}

static void encode_image_wire(uint8_t *p, const ikb_image_info_t *in) {
    wr_u32_le(p + 0x00u, in->text_offset);
    wr_u16_le(p + 0x04u, in->orig_w);
    wr_u16_le(p + 0x06u, in->orig_h);
    wr_u16_le(p + 0x08u, in->enc_w);
    wr_u16_le(p + 0x0Au, in->enc_h);
    wr_u16_le(p + 0x0Cu, in->stride);
    p[0x0Eu] = in->pixel_fmt;
    p[0x0Fu] = in->codec;
    wr_u16_le(p + 0x10u, (uint16_t)(in->flags & IKB_IMG_FLAG_KNOWN_MASK));
    wr_u16_le(p + 0x12u, in->alt_len);
    wr_u32_le(p + 0x14u, in->alt_offset);
    wr_u32_le(p + 0x18u, in->data_offset);
    wr_u32_le(p + 0x1Cu, in->data_size);
    wr_u32_le(p + 0x20u, in->raw_size);
    wr_u32_le(p + 0x24u, in->data_crc32);
}

static void decode_ikc_header_wire(const uint8_t *buf, ikc_header_t *hdr) {
    hdr->version          = rd_u16_le(buf + 0x04u);
    hdr->flags            = rd_u16_le(buf + 0x06u);
    hdr->chapter_uid      = rd_u32_le(buf + 0x08u);
    hdr->total_size       = rd_u32_le(buf + 0x0Cu);
    hdr->meta_text_size   = rd_u32_le(buf + 0x10u);
    hdr->text_offset      = rd_u32_le(buf + 0x14u);
    hdr->text_raw_size    = rd_u32_le(buf + 0x18u);
    hdr->text_disk_size   = rd_u32_le(buf + 0x1Cu);
    hdr->text_codec       = buf[0x20u];
    hdr->reserved0        = buf[0x21u];
    hdr->footnote_count   = rd_u16_le(buf + 0x22u);
    hdr->image_count      = rd_u16_le(buf + 0x24u);
    hdr->reserved1        = rd_u16_le(buf + 0x26u);
    hdr->span_count       = rd_u32_le(buf + 0x28u);
    hdr->str_pool_offset  = rd_u32_le(buf + 0x2Cu);
    hdr->str_pool_size    = rd_u32_le(buf + 0x30u);
    hdr->char_count_utf16 = rd_u32_le(buf + 0x34u);
    hdr->header_crc32     = rd_u32_le(buf + 0x38u);
    hdr->meta_text_crc32  = rd_u32_le(buf + 0x3Cu);
}

static void encode_ikc_header_wire(uint8_t *buf, ikc_header_t *hdr) {
    buf[0] = 0x49u; /* 'I' */
    buf[1] = 0x4Bu; /* 'K' */
    buf[2] = 0x43u; /* 'C' */
    buf[3] = 0x31u; /* '1' */
    wr_u16_le(buf + 0x04u, hdr->version);
    wr_u16_le(buf + 0x06u, hdr->flags);
    wr_u32_le(buf + 0x08u, hdr->chapter_uid);
    wr_u32_le(buf + 0x0Cu, hdr->total_size);
    wr_u32_le(buf + 0x10u, hdr->meta_text_size);
    wr_u32_le(buf + 0x14u, hdr->text_offset);
    wr_u32_le(buf + 0x18u, hdr->text_raw_size);
    wr_u32_le(buf + 0x1Cu, hdr->text_disk_size);
    buf[0x20u] = hdr->text_codec;
    buf[0x21u] = 0u;
    wr_u16_le(buf + 0x22u, hdr->footnote_count);
    wr_u16_le(buf + 0x24u, hdr->image_count);
    wr_u16_le(buf + 0x26u, 0u);
    wr_u32_le(buf + 0x28u, hdr->span_count);
    wr_u32_le(buf + 0x2Cu, hdr->str_pool_offset);
    wr_u32_le(buf + 0x30u, hdr->str_pool_size);
    wr_u32_le(buf + 0x34u, hdr->char_count_utf16);
    hdr->header_crc32 = ikb_crc32(buf, IKC_HEADER_CRC_COVER_SIZE);
    wr_u32_le(buf + 0x38u, hdr->header_crc32);
    wr_u32_le(buf + 0x3Cu, hdr->meta_text_crc32);
}

/* -------------------------------------------------------------------------
 * Header & Content validation (design.md §3.1, §4.1–§4.5, §6.1–§6.2)
 * ------------------------------------------------------------------------- */
static bool is_all_zero(const uint8_t *p, size_t n) {
    for (size_t i = 0u; i < n; i++) {
        if (p[i] != 0u) {
            return false;
        }
    }
    return true;
}

static ikb_err_t validate_ikc_header(const ikc_header_t *hdr, uint32_t expected_slice_size,
                                     const ikb_limits_t *limits) {
    if (hdr->version != IKC_VERSION) {
        return IKB_ERR_UNSUPPORTED;
    }
    if ((hdr->flags & IKC_FLAG_INCOMPAT_MASK) != 0u) {
        return IKB_ERR_UNSUPPORTED;
    }

    if (hdr->total_size < IKC_HEADER_SIZE || (hdr->total_size & 3u) != 0u) {
        return IKB_ERR_FORMAT;
    }
    if (hdr->total_size != expected_slice_size) {
        return IKB_ERR_FORMAT;
    }
    if (hdr->meta_text_size < IKC_HEADER_SIZE
        || (hdr->meta_text_size & 3u) != 0u
        || hdr->meta_text_size > hdr->total_size) {
        return IKB_ERR_FORMAT;
    }

    /* flags consistency (design.md §4.2) */
    bool flag_has_images    = (hdr->flags & IKC_FLAG_HAS_IMAGES) != 0u;
    bool flag_has_footnotes = (hdr->flags & IKC_FLAG_HAS_FOOTNOTES) != 0u;
    bool flag_has_spans     = (hdr->flags & IKC_FLAG_HAS_SPANS) != 0u;
    bool flag_has_missing   = (hdr->flags & IKC_FLAG_HAS_MISSING_IMAGES) != 0u;

    if (flag_has_images != (hdr->image_count > 0u)) {
        return IKB_ERR_FORMAT;
    }
    if (flag_has_footnotes != (hdr->footnote_count > 0u)) {
        return IKB_ERR_FORMAT;
    }
    if (flag_has_spans != (hdr->span_count > 0u)) {
        return IKB_ERR_FORMAT;
    }
    if (hdr->image_count == 0u && flag_has_missing) {
        return IKB_ERR_FORMAT;
    }

    /* text_codec & text_raw_size invariants (design.md §3.3, §4.2) */
    if (hdr->text_codec != (uint8_t)IKB_CODEC_RAW && hdr->text_codec != (uint8_t)IKB_CODEC_LZ4_RAW) {
        return IKB_ERR_FORMAT;
    }
    if (hdr->text_codec == (uint8_t)IKB_CODEC_RAW) {
        if (hdr->text_disk_size != hdr->text_raw_size) {
            return IKB_ERR_FORMAT;
        }
    } else {
        if (hdr->text_raw_size < 13u || hdr->text_disk_size == 0u || hdr->text_disk_size >= hdr->text_raw_size) {
            return IKB_ERR_FORMAT;
        }
    }

    if (hdr->image_count > 0u && (uint64_t)hdr->text_raw_size < (uint64_t)hdr->image_count * 3ull) {
        return IKB_ERR_FORMAT;
    }
    if (hdr->text_raw_size == 0u && hdr->char_count_utf16 != 0u) {
        return IKB_ERR_FORMAT;
    }

    /* Canonical layout equations (design.md §4.1) */
    uint64_t tables_end = (uint64_t)IKC_HEADER_SIZE
                        + (uint64_t)hdr->span_count * (uint64_t)IKC_SPAN_ENTRY_SIZE
                        + (uint64_t)hdr->footnote_count * (uint64_t)IKC_FOOTNOTE_ENTRY_SIZE
                        + (uint64_t)hdr->image_count * (uint64_t)IKC_IMAGE_ENTRY_SIZE;
    if (tables_end > (uint64_t)hdr->meta_text_size) {
        return IKB_ERR_FORMAT;
    }

    uint64_t pool_end = tables_end;
    if (hdr->str_pool_size > 0u) {
        if ((uint64_t)hdr->str_pool_offset != tables_end) {
            return IKB_ERR_FORMAT;
        }
        if (!ikb_align4_u64((uint64_t)hdr->str_pool_offset + (uint64_t)hdr->str_pool_size, &pool_end)) {
            return IKB_ERR_FORMAT;
        }
    } else {
        if (hdr->str_pool_offset != 0u) {
            return IKB_ERR_FORMAT;
        }
    }

    if ((uint64_t)hdr->text_offset != pool_end) {
        return IKB_ERR_FORMAT;
    }

    uint64_t expected_meta_text = 0ull;
    if (!ikb_align4_u64((uint64_t)hdr->text_offset + (uint64_t)hdr->text_disk_size, &expected_meta_text)) {
        return IKB_ERR_FORMAT;
    }
    if (expected_meta_text != (uint64_t)hdr->meta_text_size) {
        return IKB_ERR_FORMAT;
    }

    if (hdr->image_count == 0u && hdr->total_size != hdr->meta_text_size) {
        return IKB_ERR_FORMAT;
    }
    if (hdr->meta_text_size == IKC_HEADER_SIZE && hdr->meta_text_crc32 != 0u) {
        return IKB_ERR_FORMAT;
    }

    /* Soft limits check (design.md §6.1, §7.1) */
    if (limits->max_text_bytes > 0u && hdr->text_raw_size > limits->max_text_bytes) {
        return IKB_ERR_LIMIT;
    }
    if (limits->max_spans > 0u && hdr->span_count > limits->max_spans) {
        return IKB_ERR_LIMIT;
    }

    return IKB_OK;
}

static bool span_order_less(const ikb_span_t *a, const ikb_span_t *b) {
    /* Strict canonical ordering: (text_offset ASC, length DESC, kind ASC, arg ASC) */
    if (a->text_offset != b->text_offset) {
        return a->text_offset < b->text_offset;
    }
    if (a->length != b->length) {
        return a->length > b->length;
    }
    if (a->kind != b->kind) {
        return a->kind < b->kind;
    }
    return a->arg < b->arg;
}

static ikb_err_t validate_image_meta_common(const ikb_image_info_t *img,
                                            uint32_t max_image_raw_bytes,
                                            bool check_disk_sizes) {
    uint8_t fmt   = img->pixel_fmt;
    uint8_t codec = img->codec;
    bool source_missing = (img->flags & IKB_IMG_FLAG_SOURCE_MISSING) != 0u;

    if (source_missing && fmt != (uint8_t)IKB_PIX_NONE) {
        return IKB_ERR_FORMAT;
    }

    if (fmt == (uint8_t)IKB_PIX_NONE) {
        if (img->enc_w != 0u || img->enc_h != 0u || img->stride != 0u || img->raw_size != 0u) {
            return IKB_ERR_FORMAT;
        }
        if (codec != (uint8_t)IKB_CODEC_RAW) {
            return IKB_ERR_FORMAT;
        }
        if (check_disk_sizes) {
            if (img->data_offset != 0u || img->data_size != 0u || img->data_crc32 != 0u) {
                return IKB_ERR_FORMAT;
            }
        }
        return IKB_OK;
    }

    if (img->enc_w == 0u || img->enc_h == 0u) {
        return IKB_ERR_FORMAT;
    }

    if (fmt == (uint8_t)IKB_PIX_JPEG || fmt == (uint8_t)IKB_PIX_PNG) {
        if (img->stride != 0u || codec != (uint8_t)IKB_CODEC_RAW || img->raw_size == 0u) {
            return IKB_ERR_FORMAT;
        }
        if (max_image_raw_bytes > 0u && img->raw_size > max_image_raw_bytes) {
            return IKB_ERR_LIMIT;
        }
        if (check_disk_sizes) {
            if (img->data_size == 0u || img->data_size != img->raw_size) {
                return IKB_ERR_FORMAT;
            }
        }
        return IKB_OK;
    }

    if (!ikb_pixel_fmt_is_native((ikb_pixel_fmt_t)fmt)) {
        return IKB_ERR_FORMAT;
    }
    if (codec != (uint8_t)IKB_CODEC_RAW
        && codec != (uint8_t)IKB_CODEC_PACKBITS
        && codec != (uint8_t)IKB_CODEC_LZ4_RAW) {
        return IKB_ERR_FORMAT;
    }

    uint16_t expected_stride = 0u;
    if (ikb_pixel_calc_stride((ikb_pixel_fmt_t)fmt, img->enc_w, &expected_stride) != IKB_OK) {
        return IKB_ERR_FORMAT;
    }
    if (img->stride != expected_stride) {
        return IKB_ERR_FORMAT;
    }

    uint64_t expected_raw = (uint64_t)img->stride * (uint64_t)img->enc_h;
    if (expected_raw != (uint64_t)img->raw_size || img->raw_size == 0u) {
        return IKB_ERR_FORMAT;
    }
    if (max_image_raw_bytes > 0u && img->raw_size > max_image_raw_bytes) {
        return IKB_ERR_LIMIT;
    }
    if (codec == (uint8_t)IKB_CODEC_LZ4_RAW && img->raw_size < 13u) {
        return IKB_ERR_FORMAT;
    }

    if (check_disk_sizes) {
        if (img->data_size == 0u) {
            return IKB_ERR_FORMAT;
        }
        if (codec == (uint8_t)IKB_CODEC_RAW && img->data_size != img->raw_size) {
            return IKB_ERR_FORMAT;
        }
        if (codec == (uint8_t)IKB_CODEC_LZ4_RAW && img->data_size >= img->raw_size) {
            return IKB_ERR_FORMAT;
        }
    }
    return IKB_OK;
}

static bool validate_footnote_text(const uint8_t *s, size_t len) {
    /* Valid UTF-8 scalar sequence; U+2028 allowed, '\n' and C0/DEL/C1 forbidden */
    size_t pos = 0u;
    while (pos < len) {
        uint32_t cp = 0u;
        size_t adv = ikb_utf8_decode_one(s + pos, len - pos, &cp);
        if (adv == 0u) {
            return false;
        }
        if (cp < 0x20u || (cp >= 0x7Fu && cp <= 0x9Fu)) {
            return false;
        }
        pos += adv;
    }
    return true;
}

/* Fallback check for QUOTE nesting depth > 32 without exceeding < 512 B stack */
static bool verify_deep_quote_parent(const ikc_chapter_view_t *v, uint32_t cur_idx,
                                     const ikb_span_t *cur_q) {
    uint8_t want_parent_arg = (uint8_t)(cur_q->arg - 1u);
    uint32_t j = cur_idx;
    while (j > 0u) {
        j--;
        ikb_span_t prev;
        decode_span_wire(v->spans_raw + (size_t)j * IKC_SPAN_ENTRY_SIZE, &prev);
        if (prev.kind != (uint8_t)IKB_SPAN_QUOTE) {
            continue;
        }
        uint32_t prev_end = prev.text_offset + prev.length;
        if (prev_end <= cur_q->text_offset) {
            continue;
        }
        /* Active enclosing or overlapping quote */
        if (cur_q->text_offset + cur_q->length > prev_end) {
            return false; /* partial overlap */
        }
        return prev.arg == want_parent_arg;
    }
    return false;
}

/* Full O(N) linear, zero-heap, < 300 B stack validator for loaded chapter view */
static ikb_err_t validate_loaded_chapter_view(const ikc_chapter_view_t *v,
                                              uint32_t meta_text_size,
                                              uint32_t total_size,
                                              const ikb_limits_t *limits,
                                              bool strict_writer_rules,
                                              uint32_t *out_utf16_count) {
    const uint8_t *text_u8 = (const uint8_t *)v->text;
    const uint32_t text_len = v->text_size;
    const bool is_verbatim = (v->flags & IKC_FLAG_TEXT_VERBATIM) != 0u;

    /* §4.5 rule 1: Text MUST NOT end with '\n' */
    if (text_len > 0u && text_u8[text_len - 1u] == (uint8_t)'\n') {
        return IKB_ERR_FORMAT;
    }

    /* 1. Validate Images[] table, U+FFFC anchors, block-image paragraph rule,
     *    alt strings, and canonical blob offsets. */
    uint64_t expected_blob_off = (uint64_t)meta_text_size;
    uint32_t prev_img_off = 0u;
    bool any_source_missing = false;

    for (uint16_t i = 0u; i < v->image_count; i++) {
        ikb_image_info_t img;
        decode_image_wire(v->images_raw + (size_t)i * IKC_IMAGE_ENTRY_SIZE, &img);

        if (strict_writer_rules && (img.flags & ~IKB_IMG_FLAG_KNOWN_MASK) != 0u) {
            return IKB_ERR_INVALID_ARG;
        }
        if (i > 0u && img.text_offset <= prev_img_off) {
            return IKB_ERR_FORMAT;
        }
        prev_img_off = img.text_offset;

        if (!ikb_range_in_bounds_u32(img.text_offset, 3u, text_len)) {
            return IKB_ERR_FORMAT;
        }
        /* Must point to U+FFFC (EF BF BC) */
        if (text_u8[img.text_offset] != 0xEFu
            || text_u8[img.text_offset + 1u] != 0xBFu
            || text_u8[img.text_offset + 2u] != 0xBCu) {
            return IKB_ERR_FORMAT;
        }

        /* Block image standalone-paragraph rule when NOT TEXT_VERBATIM (§4.3(3) rule 2) */
        if ((img.flags & IKB_IMG_FLAG_IS_INLINE) == 0u && !is_verbatim) {
            bool at_para_start = (img.text_offset == 0u) || (text_u8[img.text_offset - 1u] == (uint8_t)'\n');
            bool at_para_end   = (img.text_offset + 3u == text_len) || (text_u8[img.text_offset + 3u] == (uint8_t)'\n');
            if (!at_para_start || !at_para_end) {
                return IKB_ERR_FORMAT;
            }
        }

        if (img.alt_len == 0u) {
            if (img.alt_offset != 0u) {
                return IKB_ERR_FORMAT;
            }
        } else {
            if (!ikb_range_in_bounds_u32(img.alt_offset, (uint32_t)img.alt_len, v->str_pool_size)) {
                return IKB_ERR_FORMAT;
            }
            if (!ikb_utf8_is_valid((const uint8_t *)v->str_pool + img.alt_offset, (size_t)img.alt_len)) {
                return IKB_ERR_FORMAT;
            }
        }

        ikb_err_t err = validate_image_meta_common(&img, limits->max_image_raw_bytes, !strict_writer_rules);
        if (err != IKB_OK) {
            return err;
        }

        if ((img.flags & IKB_IMG_FLAG_SOURCE_MISSING) != 0u) {
            any_source_missing = true;
        }

        if (!strict_writer_rules) {
            if (img.data_size == 0u) {
                if (img.data_offset != 0u || img.data_crc32 != 0u) {
                    return IKB_ERR_FORMAT;
                }
            } else {
                if ((uint64_t)img.data_offset != expected_blob_off) {
                    return IKB_ERR_FORMAT;
                }
                if (!ikb_range_in_bounds_u64(expected_blob_off, (uint64_t)img.data_size, (uint64_t)total_size)) {
                    return IKB_ERR_FORMAT;
                }
                if (!ikb_align4_u64(expected_blob_off + (uint64_t)img.data_size, &expected_blob_off)) {
                    return IKB_ERR_FORMAT;
                }
            }
        }
    }

    if (!strict_writer_rules && expected_blob_off != (uint64_t)total_size) {
        return IKB_ERR_FORMAT;
    }
    if (((v->flags & IKC_FLAG_HAS_MISSING_IMAGES) != 0u) != any_source_missing) {
        return IKB_ERR_FORMAT;
    }

    /* 2. Validate Text UTF-8 scalar validity, C0/C1 control chars, '\t' inside CODE_BLOCK,
     *    1-to-1 U+FFFC count, and UTF-16 code unit count. Also pre-verify Spans[] first! */

    /* Validate Spans[] first (checking codepoint boundaries via ikb_utf8_is_boundary,
     * which becomes 100% sound once full UTF-8 scalar validity is verified right below). */
    ikb_span_t prev_sp;
    memset(&prev_sp, 0, sizeof(prev_sp));
    bool have_hc = false;
    uint32_t hc_end = 0u;
    uint16_t hc_img_cursor = 0u;
    uint32_t next_nl = 0u;
    bool have_next_nl = false;

    /* 16-entry QUOTE stack = 64 B on stack; deeper nesting falls back to backward scan */
    uint32_t quote_ends[16];
    uint32_t quote_depth = 0u;
    bool quote_overflow = false;

    for (uint32_t i = 0u; i < v->span_count; i++) {
        ikb_span_t sp;
        decode_span_wire(v->spans_raw + (size_t)i * IKC_SPAN_ENTRY_SIZE, &sp);

        if (strict_writer_rules && sp.flags != 0u) {
            return IKB_ERR_INVALID_ARG;
        }
        if (i > 0u && !span_order_less(&prev_sp, &sp)) {
            return IKB_ERR_FORMAT;
        }
        prev_sp = sp;

        if (!ikb_range_in_bounds_u32(sp.text_offset, sp.length, text_len)) {
            return IKB_ERR_FORMAT;
        }
        uint32_t sp_end = sp.text_offset + sp.length;
        if (!ikb_utf8_is_boundary(text_u8, text_len, sp.text_offset)
            || !ikb_utf8_is_boundary(text_u8, text_len, sp_end)) {
            return IKB_ERR_FORMAT;
        }

        /* Writer rule (§1.3, §4.3(1), §6.2): v1 writers MUST NOT emit reserved v2 or unknown kinds */
        if (strict_writer_rules) {
            bool valid_v1_kind = (sp.kind >= 1u && sp.kind <= 5u)
                              || (sp.kind >= 16u && sp.kind <= 22u)
                              || (sp.kind >= 128u);
            if (!valid_v1_kind) {
                return IKB_ERR_FORMAT;
            }
        }

        if (sp.kind >= 1u && sp.kind <= 4u) {
            /* Block spans 1..4: length > 0 and paragraph boundary aligned */
            if (sp.length == 0u) {
                return IKB_ERR_FORMAT;
            }
            bool start_ok = (sp.text_offset == 0u) || (text_u8[sp.text_offset - 1u] == (uint8_t)'\n');
            bool end_ok   = (sp_end == text_len)   || (text_u8[sp_end] == (uint8_t)'\n');
            if (!start_ok || !end_ok) {
                return IKB_ERR_FORMAT;
            }

            if (sp.kind == (uint8_t)IKB_SPAN_HEADING) {
                if (sp.arg < 1u || sp.arg > 6u) {
                    return IKB_ERR_FORMAT;
                }
            } else if (sp.kind == (uint8_t)IKB_SPAN_ALIGN) {
                if (sp.arg > (uint8_t)IKB_ALIGN_RIGHT) {
                    return IKB_ERR_FORMAT;
                }
            } else if (sp.kind == (uint8_t)IKB_SPAN_CODE_BLOCK) {
                if (strict_writer_rules && sp.arg != 0u) {
                    return IKB_ERR_FORMAT;
                }
            }

            /* HEADING and CODE_BLOCK: mutually & self non-overlapping, no block-image coverage */
            if (sp.kind == (uint8_t)IKB_SPAN_HEADING || sp.kind == (uint8_t)IKB_SPAN_CODE_BLOCK) {
                if (have_hc && sp.text_offset < hc_end) {
                    return IKB_ERR_FORMAT;
                }
                have_hc = true;
                hc_end  = sp_end;

                while (hc_img_cursor < v->image_count) {
                    ikb_image_info_t img;
                    decode_image_wire(v->images_raw + (size_t)hc_img_cursor * IKC_IMAGE_ENTRY_SIZE, &img);
                    if (img.text_offset >= sp_end) {
                        break;
                    }
                    if (img.text_offset >= sp.text_offset) {
                        if ((img.flags & IKB_IMG_FLAG_IS_INLINE) == 0u) {
                            return IKB_ERR_FORMAT;
                        }
                    }
                    hc_img_cursor++;
                }
            }

            /* QUOTE nesting rule (§4.3(1) rule 3) */
            if (sp.kind == (uint8_t)IKB_SPAN_QUOTE) {
                if (sp.arg == 0u) {
                    return IKB_ERR_FORMAT;
                }
                if (!quote_overflow) {
                    while (quote_depth > 0u && quote_ends[quote_depth - 1u] <= sp.text_offset) {
                        quote_depth--;
                    }
                    if (quote_depth == 0u) {
                        if (sp.arg != 1u) {
                            return IKB_ERR_FORMAT;
                        }
                    } else {
                        if (sp_end > quote_ends[quote_depth - 1u]) {
                            return IKB_ERR_FORMAT; /* partial overlap */
                        }
                        if ((uint32_t)sp.arg != quote_depth + 1u) {
                            return IKB_ERR_FORMAT;
                        }
                    }
                    if (quote_depth < 16u) {
                        quote_ends[quote_depth++] = sp_end;
                    } else {
                        quote_overflow = true;
                    }
                }
                if (quote_overflow) {
                    if (sp.arg == 1u) {
                        /* Must have no active enclosing quote */
                        if (verify_deep_quote_parent(v, i, &sp)) {
                            return IKB_ERR_FORMAT;
                        }
                    } else if (!verify_deep_quote_parent(v, i, &sp)) {
                        return IKB_ERR_FORMAT;
                    }
                }
            }
        } else if (sp.kind == (uint8_t)IKB_SPAN_HR) {
            /* §4.3(1) rule 5: length == 0 and points to start of an empty paragraph */
            if (sp.length != 0u) {
                return IKB_ERR_FORMAT;
            }
            if (strict_writer_rules && sp.arg != 0u) {
                return IKB_ERR_FORMAT;
            }
            uint32_t o = sp.text_offset;
            bool valid_hr = (o == 0u && (text_len == 0u || text_u8[0] == (uint8_t)'\n'))
                         || (o > 0u && o < text_len && text_u8[o - 1u] == (uint8_t)'\n' && text_u8[o] == (uint8_t)'\n');
            if (!valid_hr) {
                return IKB_ERR_FORMAT;
            }
        } else if (sp.kind >= 16u && sp.kind <= 22u) {
            /* Known inline spans 16..22: length > 0 and MUST NOT cross '\n' */
            if (sp.length == 0u) {
                return IKB_ERR_FORMAT;
            }
            if (strict_writer_rules && sp.arg != 0u) {
                return IKB_ERR_FORMAT;
            }
            if (!have_next_nl || next_nl < sp.text_offset) {
                next_nl = sp.text_offset;
                while (next_nl < text_len && text_u8[next_nl] != (uint8_t)'\n') {
                    next_nl++;
                }
                have_next_nl = true;
            }
            if (next_nl < sp_end) {
                return IKB_ERR_FORMAT;
            }
        }
        /* Unknown / reserved kinds on read are ignored per §4.3(1) & §6.2 */
    }

    /* 3. Validate Footnotes[] (§4.3(2)) */
    uint32_t prev_fn_off = 0u;
    for (uint16_t i = 0u; i < v->footnote_count; i++) {
        ikb_footnote_t fn;
        decode_footnote_wire(v->footnotes_raw + (size_t)i * IKC_FOOTNOTE_ENTRY_SIZE, &fn);

        if (strict_writer_rules && fn.flags != 0u) {
            return IKB_ERR_INVALID_ARG;
        }
        if (i > 0u && fn.text_offset < prev_fn_off) {
            return IKB_ERR_FORMAT;
        }
        prev_fn_off = fn.text_offset;

        if (!ikb_utf8_is_boundary(text_u8, text_len, fn.text_offset)) {
            return IKB_ERR_FORMAT;
        }
        if (!ikb_range_in_bounds_u32(fn.str_offset, (uint32_t)fn.str_len, v->str_pool_size)) {
            return IKB_ERR_FORMAT;
        }
        if (!validate_footnote_text((const uint8_t *)v->str_pool + fn.str_offset, (size_t)fn.str_len)) {
            return IKB_ERR_FORMAT;
        }
    }

    /* 4. Single linear UTF-8 & control-char pass over Text */
    uint32_t utf16_units = 0u;
    uint32_t ufffc_count = 0u;
    uint32_t cb_span_idx = 0u;
    uint32_t cb_cur_start = 0u;
    uint32_t cb_cur_end   = 0u;

    uint32_t pos = 0u;
    while (pos < text_len) {
        uint32_t cp = 0u;
        size_t adv = ikb_utf8_decode_one(text_u8 + pos, (size_t)(text_len - pos), &cp);
        if (adv == 0u) {
            return IKB_ERR_FORMAT;
        }

        if (cp < 0x20u || (cp >= 0x7Fu && cp <= 0x9Fu)) {
            if (cp == 0x0Au) {
                /* Allowed paragraph separator */
            } else if (cp == 0x09u) {
                /* Tab is ONLY allowed inside IKB_SPAN_CODE_BLOCK coverage (§3.1, §4.5 rule 5) */
                while (cb_cur_end <= pos && cb_span_idx < v->span_count) {
                    ikb_span_t sp;
                    decode_span_wire(v->spans_raw + (size_t)cb_span_idx * IKC_SPAN_ENTRY_SIZE, &sp);
                    cb_span_idx++;
                    if (sp.kind == (uint8_t)IKB_SPAN_CODE_BLOCK) {
                        cb_cur_start = sp.text_offset;
                        cb_cur_end   = sp.text_offset + sp.length;
                    }
                }
                if (!(pos >= cb_cur_start && pos < cb_cur_end)) {
                    return IKB_ERR_FORMAT;
                }
            } else {
                return IKB_ERR_FORMAT;
            }
        } else if (cp == 0xFFFCu) {
            ufffc_count++;
        }

        uint32_t add_u16 = (cp > 0xFFFFu) ? 2u : 1u;
        if (utf16_units > UINT32_MAX - add_u16) {
            return IKB_ERR_LIMIT;
        }
        utf16_units += add_u16;
        pos += (uint32_t)adv;
    }

    /* Every U+FFFC in Text MUST match an Images[] entry 1-to-1 */
    if (ufffc_count != (uint32_t)v->image_count) {
        return IKB_ERR_FORMAT;
    }

    if (v->char_count_utf16 != 0u && v->char_count_utf16 != utf16_units) {
        return IKB_ERR_FORMAT;
    }
    if (out_utf16_count != NULL) {
        *out_utf16_count = utf16_units;
    }

    return IKB_OK;
}

/* -------------------------------------------------------------------------
 * Public IKC1 reader functions (design.md §7.2)
 * ------------------------------------------------------------------------- */
ikb_err_t ikc_open_slice(ikc_reader_t *r, const ikb_io_t *io,
                         uint64_t base_offset, uint32_t slice_size,
                         const ikb_limits_t *limits) {
    if (r == NULL || io == NULL || io->read_at == NULL || io->get_size == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    memset(r, 0, sizeof(*r));

    uint64_t backing_size = 0ull;
    ikb_err_t err = io->get_size(io->ctx, &backing_size);
    if (err != IKB_OK) {
        return err;
    }
    if (slice_size < IKC_HEADER_SIZE || (slice_size & 3u) != 0u) {
        return IKB_ERR_FORMAT;
    }
    if (!ikb_range_in_bounds_u64(base_offset, (uint64_t)slice_size, backing_size)) {
        return IKB_ERR_FORMAT;
    }

    uint8_t buf[IKC_HEADER_SIZE];
    err = io->read_at(io->ctx, base_offset, buf, IKC_HEADER_SIZE);
    if (err != IKB_OK) {
        return err;
    }

    if (buf[0] != 0x49u || buf[1] != 0x4Bu || buf[2] != 0x43u || buf[3] != 0x31u) {
        return IKB_ERR_FORMAT;
    }

    uint32_t calc_crc = ikb_crc32(buf, IKC_HEADER_CRC_COVER_SIZE);
    uint32_t file_crc = rd_u32_le(buf + 0x38u);
    if (calc_crc != file_crc) {
        return IKB_ERR_CRC;
    }

    ikb_resolve_limits(limits, &r->limits);
    decode_ikc_header_wire(buf, &r->hdr);

    err = validate_ikc_header(&r->hdr, slice_size, &r->limits);
    if (err != IKB_OK) {
        return err;
    }

    r->io          = *io;
    r->base_offset = base_offset;
    r->slice_size  = slice_size;
    return IKB_OK;
}

ikb_err_t ikc_open(ikc_reader_t *r, const ikb_io_t *io, const ikb_limits_t *limits) {
    if (r == NULL || io == NULL || io->get_size == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    uint64_t file_size = 0ull;
    ikb_err_t err = io->get_size(io->ctx, &file_size);
    if (err != IKB_OK) {
        return err;
    }
    if (file_size < IKC_HEADER_SIZE || file_size > (uint64_t)UINT32_MAX) {
        return IKB_ERR_FORMAT;
    }
    return ikc_open_slice(r, io, 0ull, (uint32_t)file_size, limits);
}

ikb_err_t ikc_load_meta_and_text(const ikc_reader_t *r, const ikb_alloc_t *alloc,
                                 const ikb_alloc_t *scratch_alloc,
                                 void **out_owner_buf, ikc_chapter_view_t *out_view) {
    if (r == NULL || alloc == NULL || alloc->alloc == NULL || alloc->free == NULL
        || out_owner_buf == NULL || out_view == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    *out_owner_buf = NULL;
    memset(out_view, 0, sizeof(*out_view));

    const ikc_header_t *hdr = &r->hdr;
    if (hdr->meta_text_size == IKC_HEADER_SIZE) {
        out_view->chapter_uid      = hdr->chapter_uid;
        out_view->flags            = hdr->flags;
        out_view->char_count_utf16 = hdr->char_count_utf16;
        out_view->text             = "";
        out_view->text_size        = 0u;
        return IKB_OK;
    }

    const size_t spans_bytes = (size_t)hdr->span_count * IKC_SPAN_ENTRY_SIZE;
    const size_t fns_bytes   = (size_t)hdr->footnote_count * IKC_FOOTNOTE_ENTRY_SIZE;
    const size_t imgs_bytes  = (size_t)hdr->image_count * IKC_IMAGE_ENTRY_SIZE;
    const size_t prefix_len  = (size_t)(hdr->text_offset - IKC_HEADER_SIZE);

    uint8_t *owner = NULL;

    if (hdr->text_codec == (uint8_t)IKB_CODEC_RAW) {
        size_t disk_len = (size_t)(hdr->meta_text_size - IKC_HEADER_SIZE);
        owner = (uint8_t *)alloc->alloc(alloc->ctx, disk_len);
        if (owner == NULL) {
            return IKB_ERR_NOMEM;
        }
        ikb_err_t err = r->io.read_at(r->io.ctx, r->base_offset + IKC_HEADER_SIZE, owner, disk_len);
        if (err != IKB_OK) {
            alloc->free(alloc->ctx, owner);
            return err;
        }
        uint32_t crc = ikb_crc32(owner, disk_len);
        if (crc != hdr->meta_text_crc32) {
            alloc->free(alloc->ctx, owner);
            return IKB_ERR_CRC;
        }

        /* Verify StringPool and Text 4-byte alignment padding bytes are 0x00 */
        if (hdr->str_pool_size > 0u) {
            size_t pool_pad_off = (size_t)(hdr->str_pool_offset - IKC_HEADER_SIZE) + (size_t)hdr->str_pool_size;
            size_t pool_pad_len = prefix_len - pool_pad_off;
            if (!is_all_zero(owner + pool_pad_off, pool_pad_len)) {
                alloc->free(alloc->ctx, owner);
                return IKB_ERR_FORMAT;
            }
        }
        size_t text_pad_off = prefix_len + (size_t)hdr->text_disk_size;
        size_t text_pad_len = disk_len - text_pad_off;
        if (!is_all_zero(owner + text_pad_off, text_pad_len)) {
            alloc->free(alloc->ctx, owner);
            return IKB_ERR_FORMAT;
        }
    } else {
        /* LZ4_RAW: owner holds [0x40..text_offset) + decompressed text_raw_size;
         * scratch holds [text_offset..meta_text_size) including 0..3 pad bytes. */
        const ikb_alloc_t *s_alloc = (scratch_alloc != NULL && scratch_alloc->alloc != NULL && scratch_alloc->free != NULL)
                                   ? scratch_alloc : alloc;

        size_t owner_len = 0u;
        if (!ikb_add_size(prefix_len, (size_t)hdr->text_raw_size, &owner_len)) {
            return IKB_ERR_LIMIT;
        }
        size_t disk_text_padded = (size_t)(hdr->meta_text_size - hdr->text_offset);

        owner = (uint8_t *)alloc->alloc(alloc->ctx, owner_len);
        if (owner == NULL) {
            return IKB_ERR_NOMEM;
        }
        uint8_t *scratch = (uint8_t *)s_alloc->alloc(s_alloc->ctx, disk_text_padded);
        if (scratch == NULL) {
            alloc->free(alloc->ctx, owner);
            return IKB_ERR_NOMEM;
        }

        ikb_err_t err = IKB_OK;
        if (prefix_len > 0u) {
            err = r->io.read_at(r->io.ctx, r->base_offset + IKC_HEADER_SIZE, owner, prefix_len);
        }
        if (err == IKB_OK) {
            err = r->io.read_at(r->io.ctx, r->base_offset + hdr->text_offset, scratch, disk_text_padded);
        }
        if (err != IKB_OK) {
            s_alloc->free(s_alloc->ctx, scratch);
            alloc->free(alloc->ctx, owner);
            return err;
        }

        uint32_t crc = ikb_crc32_update(0u, owner, prefix_len);
        crc = ikb_crc32_update(crc, scratch, disk_text_padded);
        if (crc != hdr->meta_text_crc32) {
            s_alloc->free(s_alloc->ctx, scratch);
            alloc->free(alloc->ctx, owner);
            return IKB_ERR_CRC;
        }

        /* Verify StringPool & compressed Text trailing 0..3 pad bytes are 0x00 */
        if (hdr->str_pool_size > 0u) {
            size_t pool_pad_off = (size_t)(hdr->str_pool_offset - IKC_HEADER_SIZE) + (size_t)hdr->str_pool_size;
            size_t pool_pad_len = prefix_len - pool_pad_off;
            if (!is_all_zero(owner + pool_pad_off, pool_pad_len)) {
                s_alloc->free(s_alloc->ctx, scratch);
                alloc->free(alloc->ctx, owner);
                return IKB_ERR_FORMAT;
            }
        }
        if (!is_all_zero(scratch + hdr->text_disk_size, disk_text_padded - (size_t)hdr->text_disk_size)) {
            s_alloc->free(s_alloc->ctx, scratch);
            alloc->free(alloc->ctx, owner);
            return IKB_ERR_FORMAT;
        }

        err = ikb_lz4_decode(scratch, (size_t)hdr->text_disk_size, owner + prefix_len, (size_t)hdr->text_raw_size);
        s_alloc->free(s_alloc->ctx, scratch);
        if (err != IKB_OK) {
            alloc->free(alloc->ctx, owner);
            return err;
        }
    }

    out_view->chapter_uid      = hdr->chapter_uid;
    out_view->flags            = hdr->flags;
    out_view->char_count_utf16 = hdr->char_count_utf16;
    out_view->spans_raw        = (hdr->span_count > 0u) ? owner : NULL;
    out_view->span_count       = hdr->span_count;
    out_view->footnotes_raw    = (hdr->footnote_count > 0u) ? (owner + spans_bytes) : NULL;
    out_view->footnote_count   = hdr->footnote_count;
    out_view->images_raw       = (hdr->image_count > 0u) ? (owner + spans_bytes + fns_bytes) : NULL;
    out_view->image_count      = hdr->image_count;
    out_view->str_pool         = (hdr->str_pool_size > 0u) ? (const char *)(owner + spans_bytes + fns_bytes + imgs_bytes) : "";
    out_view->str_pool_size    = hdr->str_pool_size;
    out_view->text             = (hdr->text_raw_size > 0u) ? (const char *)(owner + prefix_len) : "";
    out_view->text_size        = hdr->text_raw_size;

    ikb_err_t err = validate_loaded_chapter_view(
        out_view, hdr->meta_text_size, hdr->total_size, &r->limits, false, NULL
    );
    if (err != IKB_OK) {
        alloc->free(alloc->ctx, owner);
        memset(out_view, 0, sizeof(*out_view));
        return err;
    }

    *out_owner_buf = owner;
    return IKB_OK;
}

ikb_err_t ikc_view_span(const ikc_chapter_view_t *v, uint32_t i, ikb_span_t *out) {
    if (v == NULL || out == NULL || i >= v->span_count || v->spans_raw == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    decode_span_wire(v->spans_raw + (size_t)i * IKC_SPAN_ENTRY_SIZE, out);
    return IKB_OK;
}

ikb_err_t ikc_view_footnote(const ikc_chapter_view_t *v, uint32_t i,
                            ikb_footnote_t *out, const char **out_text) {
    if (v == NULL || out == NULL || i >= (uint32_t)v->footnote_count || v->footnotes_raw == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    decode_footnote_wire(v->footnotes_raw + (size_t)i * IKC_FOOTNOTE_ENTRY_SIZE, out);
    if (!ikb_range_in_bounds_u32(out->str_offset, (uint32_t)out->str_len, v->str_pool_size)) {
        return IKB_ERR_FORMAT;
    }
    if (out_text != NULL) {
        *out_text = (out->str_len > 0u) ? (v->str_pool + out->str_offset) : "";
    }
    return IKB_OK;
}

ikb_err_t ikc_view_image(const ikc_chapter_view_t *v, uint32_t i,
                         ikb_image_info_t *out, const char **out_alt) {
    if (v == NULL || out == NULL || i >= (uint32_t)v->image_count || v->images_raw == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    decode_image_wire(v->images_raw + (size_t)i * IKC_IMAGE_ENTRY_SIZE, out);
    if (!ikb_range_in_bounds_u32(out->alt_offset, (uint32_t)out->alt_len, v->str_pool_size)) {
        return IKB_ERR_FORMAT;
    }
    if (out_alt != NULL) {
        *out_alt = (out->alt_len > 0u) ? (v->str_pool + out->alt_offset) : "";
    }
    return IKB_OK;
}

static ikb_err_t verify_blob_bounds_and_pad(const ikc_reader_t *r, const ikb_image_info_t *img,
                                            uint32_t *out_pad_len) {
    if (img->data_offset < r->hdr.meta_text_size || (img->data_offset & 3u) != 0u) {
        return IKB_ERR_FORMAT;
    }
    uint32_t aligned_end = 0u;
    if (!ikb_range_in_bounds_u32(img->data_offset, img->data_size, r->hdr.total_size)) {
        return IKB_ERR_FORMAT;
    }
    if (!ikb_align4_u32(img->data_offset + img->data_size, &aligned_end) || aligned_end > r->hdr.total_size) {
        return IKB_ERR_FORMAT;
    }
    *out_pad_len = aligned_end - (img->data_offset + img->data_size);
    return IKB_OK;
}

ikb_err_t ikc_read_image_blob(const ikc_reader_t *r, const ikb_image_info_t *img,
                              void *out_blob, size_t out_cap) {
    if (r == NULL || img == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    ikb_err_t err = validate_image_meta_common(img, r->limits.max_image_raw_bytes, true);
    if (err != IKB_OK) {
        return err;
    }
    if (img->pixel_fmt == (uint8_t)IKB_PIX_NONE) {
        return IKB_OK;
    }
    if (out_blob == NULL || out_cap < (size_t)img->data_size) {
        return IKB_ERR_INVALID_ARG;
    }

    uint32_t pad_len = 0u;
    err = verify_blob_bounds_and_pad(r, img, &pad_len);
    if (err != IKB_OK) {
        return err;
    }

    err = r->io.read_at(r->io.ctx, r->base_offset + img->data_offset, out_blob, (size_t)img->data_size);
    if (err != IKB_OK) {
        return err;
    }
    uint32_t crc = ikb_crc32(out_blob, (size_t)img->data_size);
    if (crc != img->data_crc32) {
        return IKB_ERR_CRC;
    }
    if (pad_len > 0u) {
        uint8_t pad[4];
        err = r->io.read_at(r->io.ctx, r->base_offset + img->data_offset + img->data_size, pad, (size_t)pad_len);
        if (err != IKB_OK) {
            return err;
        }
        if (!is_all_zero(pad, (size_t)pad_len)) {
            return IKB_ERR_FORMAT;
        }
    }
    return IKB_OK;
}

ikb_err_t ikc_decode_image(const ikc_reader_t *r, const ikb_image_info_t *img,
                           const ikb_alloc_t *scratch_alloc,
                           ikb_pixel_fmt_t target_fmt, ikb_dither_t dither,
                           void *out_pixels, size_t out_cap) {
    if (r == NULL || img == NULL || out_pixels == NULL || !ikb_pixel_fmt_is_native(target_fmt)) {
        return IKB_ERR_INVALID_ARG;
    }
    ikb_err_t err = validate_image_meta_common(img, r->limits.max_image_raw_bytes, true);
    if (err != IKB_OK) {
        return err;
    }
    if (img->pixel_fmt == (uint8_t)IKB_PIX_JPEG || img->pixel_fmt == (uint8_t)IKB_PIX_PNG) {
        return IKB_ERR_UNSUPPORTED;
    }
    if (img->pixel_fmt == (uint8_t)IKB_PIX_NONE) {
        return IKB_ERR_NOT_FOUND;
    }

    uint32_t pad_len = 0u;
    err = verify_blob_bounds_and_pad(r, img, &pad_len);
    if (err != IKB_OK) {
        return err;
    }

    /* Stream-verify data_crc32 + zero padding using 256 B stack buffer (< 384 B stack) */
    uint8_t chunk[256];
    uint32_t rem = img->data_size;
    uint64_t off = r->base_offset + img->data_offset;
    uint32_t crc = 0u;
    while (rem > 0u) {
        size_t take = (rem > sizeof(chunk)) ? sizeof(chunk) : (size_t)rem;
        err = r->io.read_at(r->io.ctx, off, chunk, take);
        if (err != IKB_OK) {
            return err;
        }
        crc = ikb_crc32_update(crc, chunk, take);
        off += (uint64_t)take;
        rem -= (uint32_t)take;
    }
    if (crc != img->data_crc32) {
        return IKB_ERR_CRC;
    }
    if (pad_len > 0u) {
        uint8_t pad[4];
        err = r->io.read_at(r->io.ctx, off, pad, (size_t)pad_len);
        if (err != IKB_OK) {
            return err;
        }
        if (!is_all_zero(pad, (size_t)pad_len)) {
            return IKB_ERR_FORMAT;
        }
    }

    return ikb_decode_native_blob_io(
        &r->io, r->base_offset + img->data_offset, img->data_size,
        img->enc_w, img->enc_h, img->stride,
        (ikb_pixel_fmt_t)img->pixel_fmt, (ikb_codec_t)img->codec, img->raw_size,
        scratch_alloc, target_fmt, dither, out_pixels, out_cap
    );
}

/* -------------------------------------------------------------------------
 * TEXT_VERBATIM external UTF-16 offset conversion & sanitization (§4.5 r7-r8)
 * ------------------------------------------------------------------------- */
ikb_err_t ikc_utf8_to_ext_utf16(const ikc_chapter_view_t *v,
                                uint32_t utf8_offset,
                                uint32_t *out_ext_utf16) {
    if (v == NULL || out_ext_utf16 == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    const uint8_t *s = (const uint8_t *)v->text;
    if (!ikb_utf8_is_boundary(s, v->text_size, utf8_offset)) {
        return IKB_ERR_INVALID_ARG;
    }

    uint32_t u16 = 0u;
    uint32_t pos = 0u;
    while (pos < utf8_offset) {
        uint32_t cp = 0u;
        size_t adv = ikb_utf8_decode_one(s + pos, (size_t)(utf8_offset - pos), &cp);
        if (adv == 0u) {
            return IKB_ERR_FORMAT;
        }
        u16 += (cp > 0xFFFFu) ? 2u : 1u;
        pos += (uint32_t)adv;
    }

    /* Subtract |{ i : Images[i].text_offset < utf8_offset }| */
    uint32_t imgs_before = 0u;
    for (uint16_t i = 0u; i < v->image_count; i++) {
        ikb_image_info_t img;
        decode_image_wire(v->images_raw + (size_t)i * IKC_IMAGE_ENTRY_SIZE, &img);
        if (img.text_offset < utf8_offset) {
            imgs_before++;
        } else {
            break;
        }
    }

    if (imgs_before > u16) {
        return IKB_ERR_FORMAT;
    }
    *out_ext_utf16 = u16 - imgs_before;
    return IKB_OK;
}

ikb_err_t ikc_ext_utf16_to_utf8(const ikc_chapter_view_t *v,
                                uint32_t ext_utf16_offset,
                                uint32_t *out_utf8_offset) {
    if (v == NULL || out_utf8_offset == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    const uint8_t *s = (const uint8_t *)v->text;
    uint32_t pos = 0u;
    uint32_t ext_u16 = 0u;
    uint16_t img_idx = 0u;
    uint32_t next_img_off = UINT32_MAX;

    if (v->image_count > 0u) {
        ikb_image_info_t img;
        decode_image_wire(v->images_raw, &img);
        next_img_off = img.text_offset;
    }

    while (pos < v->text_size) {
        if (ext_u16 == ext_utf16_offset) {
            *out_utf8_offset = pos;
            return IKB_OK;
        }

        uint32_t cp = 0u;
        size_t adv = ikb_utf8_decode_one(s + pos, (size_t)(v->text_size - pos), &cp);
        if (adv == 0u) {
            return IKB_ERR_FORMAT;
        }

        if (pos == next_img_off) {
            /* U+FFFC placeholder: contributes 0 to ext_utf16 */
            img_idx++;
            if (img_idx < v->image_count) {
                ikb_image_info_t img;
                decode_image_wire(v->images_raw + (size_t)img_idx * IKC_IMAGE_ENTRY_SIZE, &img);
                next_img_off = img.text_offset;
            } else {
                next_img_off = UINT32_MAX;
            }
            pos += (uint32_t)adv;
            continue;
        }

        uint32_t step_u16 = (cp > 0xFFFFu) ? 2u : 1u;
        if (ext_u16 + step_u16 > ext_utf16_offset) {
            /* Target fell on low surrogate of an astral scalar; snap to scalar start */
            *out_utf8_offset = pos;
            return IKB_OK;
        }
        ext_u16 += step_u16;
        pos += (uint32_t)adv;
    }

    if (ext_u16 == ext_utf16_offset) {
        *out_utf8_offset = pos;
        return IKB_OK;
    }
    return IKB_ERR_INVALID_ARG;
}

ikb_err_t ikc_sanitize_verbatim_utf8(const char *src, size_t src_len,
                                     bool allow_tab,
                                     char *dst, size_t dst_cap,
                                     size_t *out_len) {
    if (out_len == NULL || (src_len > 0u && src == NULL)) {
        return IKB_ERR_INVALID_ARG;
    }

    const uint8_t *in = (const uint8_t *)src;
    uint8_t *out = (uint8_t *)dst;
    size_t ip = 0u;
    size_t op = 0u;

    while (ip < src_len) {
        uint32_t cp = 0u;
        size_t adv = ikb_utf8_decode_one(in + ip, src_len - ip, &cp);
        if (adv == 0u) {
            return IKB_ERR_FORMAT;
        }

        const uint8_t *rep = in + ip;
        size_t rep_len = adv;
        uint8_t single = 0u;
        static const uint8_t k_zwsp[3] = { 0xE2u, 0x80u, 0x8Bu }; /* U+200B */

        if (cp == 0x0Du) {
            if (ip + 1u < src_len && in[ip + 1u] == 0x0Au) {
                rep = k_zwsp;
                rep_len = 3u;
            } else {
                single = 0x0Au;
                rep = &single;
                rep_len = 1u;
            }
        } else if (cp == 0x09u) {
            single = allow_tab ? 0x09u : 0x20u;
            rep = &single;
            rep_len = 1u;
        } else if (cp == 0x0Au) {
            single = 0x0Au;
            rep = &single;
            rep_len = 1u;
        } else if (cp < 0x20u || (cp >= 0x7Fu && cp <= 0x9Fu)) {
            rep = k_zwsp;
            rep_len = 3u;
        }

        if (!ikb_add_size(op, rep_len, &op)) {
            return IKB_ERR_LIMIT;
        }
        if (out != NULL) {
            if (op > dst_cap) {
                return IKB_ERR_LIMIT;
            }
            memcpy(out + (op - rep_len), rep, rep_len);
        }
        ip += adv;
    }

    *out_len = op;
    return IKB_OK;
}

/* -------------------------------------------------------------------------
 * IKC1 writer (design.md §4.1, §7.2)
 * Uses ikb_crc32_combine() so write-only dst (dst->read_at == NULL) works.
 * Stack usage: < 384 B!
 * ------------------------------------------------------------------------- */
typedef struct {
    const ikb_io_t *dst;
    uint64_t        cur_offset;
    uint64_t        bytes_written;
    uint32_t        crc;
} ikc_blob_sink_t;

static ikb_err_t ikc_blob_sink_write(void *sink_ptr, const void *buf, size_t n) {
    if (n == 0u) {
        return IKB_OK;
    }
    if (sink_ptr == NULL || buf == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    ikc_blob_sink_t *s = (ikc_blob_sink_t *)sink_ptr;
    if (s->bytes_written > (uint64_t)UINT32_MAX - (uint64_t)n) {
        return IKB_ERR_LIMIT;
    }
    ikb_err_t err = s->dst->write_at(s->dst->ctx, s->cur_offset, buf, n);
    if (err != IKB_OK) {
        return err;
    }
    s->crc = ikb_crc32_update(s->crc, buf, n);
    s->cur_offset += (uint64_t)n;
    s->bytes_written += (uint64_t)n;
    return IKB_OK;
}

static ikb_err_t ikc_write_populate_and_validate(const ikc_build_meta_t *meta,
                                                 uint16_t auto_flags,
                                                 uint32_t pool_end,
                                                 uint8_t *prefix_buf,
                                                 uint32_t *out_pool_size,
                                                 uint32_t *out_utf16_count) {
    const size_t spans_bytes = (size_t)meta->span_count * IKC_SPAN_ENTRY_SIZE;
    const size_t fns_bytes   = (size_t)meta->footnote_count * IKC_FOOTNOTE_ENTRY_SIZE;
    const size_t imgs_bytes  = (size_t)meta->image_count * IKC_IMAGE_ENTRY_SIZE;
    uint8_t *spans_wire = prefix_buf;
    uint8_t *fns_wire   = spans_wire + spans_bytes;
    uint8_t *imgs_wire  = fns_wire + fns_bytes;
    uint8_t *pool_wire  = imgs_wire + imgs_bytes;

    for (uint32_t i = 0u; i < meta->span_count; i++) {
        encode_span_wire(spans_wire + (size_t)i * IKC_SPAN_ENTRY_SIZE, &meta->spans[i]);
    }

    uint32_t pool_cursor = 0u;
    for (uint16_t i = 0u; i < meta->footnote_count; i++) {
        uint16_t slen = meta->footnotes[i].text_len;
        uint32_t soff = (slen > 0u) ? pool_cursor : 0u;
        if (slen > 0u) {
            memcpy(pool_wire + pool_cursor, meta->footnotes[i].text, (size_t)slen);
            pool_cursor += (uint32_t)slen;
        }
        encode_footnote_wire(fns_wire + (size_t)i * IKC_FOOTNOTE_ENTRY_SIZE,
                             meta->footnotes[i].text_offset, soff, slen);
    }

    for (uint16_t i = 0u; i < meta->image_count; i++) {
        const ikc_image_input_t *src_img = &meta->images[i];
        if ((src_img->flags & ~IKB_IMG_FLAG_KNOWN_MASK) != 0u) {
            return IKB_ERR_INVALID_ARG;
        }
        uint16_t alen = src_img->alt_len;
        uint32_t aoff = (alen > 0u) ? pool_cursor : 0u;
        if (alen > 0u) {
            memcpy(pool_wire + pool_cursor, src_img->alt, (size_t)alen);
            pool_cursor += (uint32_t)alen;
        }

        ikb_image_info_t info;
        memset(&info, 0, sizeof(info));
        info.text_offset = src_img->text_offset;
        info.orig_w      = (src_img->orig_w == 0u && src_img->enc_w > 0u) ? src_img->enc_w : src_img->orig_w;
        info.orig_h      = (src_img->orig_h == 0u && src_img->enc_h > 0u) ? src_img->enc_h : src_img->orig_h;
        info.enc_w       = src_img->enc_w;
        info.enc_h       = src_img->enc_h;
        info.stride      = src_img->stride;
        info.pixel_fmt   = src_img->pixel_fmt;
        info.codec       = src_img->codec;
        info.flags       = src_img->flags;
        info.alt_len     = alen;
        info.alt_offset  = aoff;
        info.raw_size    = src_img->raw_size;
        encode_image_wire(imgs_wire + (size_t)i * IKC_IMAGE_ENTRY_SIZE, &info);
    }

    ikc_chapter_view_t tmp_view;
    memset(&tmp_view, 0, sizeof(tmp_view));
    tmp_view.chapter_uid      = meta->chapter_uid;
    tmp_view.flags            = auto_flags;
    tmp_view.char_count_utf16 = meta->char_count_utf16;
    tmp_view.text             = (meta->text_size > 0u) ? meta->text : "";
    tmp_view.text_size        = meta->text_size;
    tmp_view.spans_raw        = (meta->span_count > 0u) ? spans_wire : NULL;
    tmp_view.span_count       = meta->span_count;
    tmp_view.footnotes_raw    = (meta->footnote_count > 0u) ? fns_wire : NULL;
    tmp_view.footnote_count   = meta->footnote_count;
    tmp_view.images_raw       = (meta->image_count > 0u) ? imgs_wire : NULL;
    tmp_view.image_count      = meta->image_count;
    tmp_view.str_pool         = (pool_cursor > 0u) ? (const char *)pool_wire : "";
    tmp_view.str_pool_size    = pool_cursor;

    ikb_limits_t unlim;
    memset(&unlim, 0, sizeof(unlim));
    *out_pool_size = pool_cursor;
    return validate_loaded_chapter_view(&tmp_view, pool_end, pool_end, &unlim, true, out_utf16_count);
}

static ikb_err_t ikc_write_emit_blobs(const ikb_io_t *dst,
                                      uint16_t image_count,
                                      uint8_t *imgs_wire,
                                      uint32_t meta_text_size,
                                      ikc_image_blob_cb emit_image,
                                      void *emit_ctx,
                                      uint32_t *out_total_size) {
    static const uint8_t k_zero_pad[4] = { 0u, 0u, 0u, 0u };
    uint64_t blob_cursor = (uint64_t)meta_text_size;

    for (uint16_t i = 0u; i < image_count; i++) {
        ikb_image_info_t info;
        decode_image_wire(imgs_wire + (size_t)i * IKC_IMAGE_ENTRY_SIZE, &info);

        if (info.pixel_fmt == (uint8_t)IKB_PIX_NONE) {
            info.data_offset = 0u;
            info.data_size   = 0u;
            info.data_crc32  = 0u;
        } else {
            ikc_blob_sink_t sink;
            sink.dst           = dst;
            sink.cur_offset    = blob_cursor;
            sink.bytes_written = 0ull;
            sink.crc           = 0u;

            ikb_err_t err = emit_image(i, ikc_blob_sink_write, &sink, emit_ctx);
            if (err != IKB_OK) {
                return err;
            }
            if (sink.bytes_written == 0ull || sink.bytes_written > (uint64_t)UINT32_MAX) {
                return IKB_ERR_FORMAT;
            }

            info.data_offset = (uint32_t)blob_cursor;
            info.data_size   = (uint32_t)sink.bytes_written;
            info.data_crc32  = sink.crc;

            if ((info.pixel_fmt == (uint8_t)IKB_PIX_JPEG || info.pixel_fmt == (uint8_t)IKB_PIX_PNG)
                && info.raw_size != info.data_size) {
                return IKB_ERR_FORMAT;
            }
            err = validate_image_meta_common(&info, 0u, true);
            if (err != IKB_OK) {
                return err;
            }

            uint64_t next_blob = 0ull;
            if (!ikb_align4_u64(blob_cursor + (uint64_t)info.data_size, &next_blob)
                || next_blob > (uint64_t)UINT32_MAX) {
                return IKB_ERR_LIMIT;
            }
            uint32_t blob_pad = (uint32_t)(next_blob - (blob_cursor + (uint64_t)info.data_size));
            if (blob_pad > 0u) {
                err = dst->write_at(dst->ctx, blob_cursor + (uint64_t)info.data_size, k_zero_pad, (size_t)blob_pad);
                if (err != IKB_OK) {
                    return err;
                }
            }
            blob_cursor = next_blob;
        }
        encode_image_wire(imgs_wire + (size_t)i * IKC_IMAGE_ENTRY_SIZE, &info);
    }

    *out_total_size = (uint32_t)blob_cursor;
    return IKB_OK;
}

static ikb_err_t ikc_write_emit_header(const ikb_io_t *dst,
                                       const ikc_build_meta_t *meta,
                                       uint16_t auto_flags,
                                       uint32_t total_size,
                                       uint32_t meta_text_size,
                                       uint32_t text_offset,
                                       uint32_t text_disk_size,
                                       uint8_t actual_text_codec,
                                       uint32_t str_pool_off,
                                       uint32_t pool_size,
                                       uint32_t utf16_val,
                                       uint32_t meta_text_crc32,
                                       ikc_header_t *out_hdr) {
    ikc_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.version          = IKC_VERSION;
    hdr.flags            = auto_flags;
    hdr.chapter_uid      = meta->chapter_uid;
    hdr.total_size       = total_size;
    hdr.meta_text_size   = meta_text_size;
    hdr.text_offset      = text_offset;
    hdr.text_raw_size    = meta->text_size;
    hdr.text_disk_size   = text_disk_size;
    hdr.text_codec       = actual_text_codec;
    hdr.footnote_count   = meta->footnote_count;
    hdr.image_count      = meta->image_count;
    hdr.span_count       = meta->span_count;
    hdr.str_pool_offset  = str_pool_off;
    hdr.str_pool_size    = pool_size;
    hdr.char_count_utf16 = utf16_val;
    hdr.meta_text_crc32  = meta_text_crc32;

    uint8_t hdr_wire[IKC_HEADER_SIZE];
    encode_ikc_header_wire(hdr_wire, &hdr);
    ikb_err_t err = dst->write_at(dst->ctx, 0ull, hdr_wire, IKC_HEADER_SIZE);
    if (err != IKB_OK) {
        return err;
    }
    if (dst->sync != NULL) {
        err = dst->sync(dst->ctx);
        if (err != IKB_OK) {
            return err;
        }
    }
    if (out_hdr != NULL) {
        *out_hdr = hdr;
    }
    return IKB_OK;
}

ikb_err_t ikc_write(const ikb_io_t *dst, const ikc_build_meta_t *meta,
                    ikc_image_blob_cb emit_image, void *emit_ctx,
                    const ikb_alloc_t *scratch_alloc, ikc_header_t *out_hdr) {
    if (dst == NULL || dst->write_at == NULL || meta == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    if ((meta->text_size > 0u && meta->text == NULL)
        || (meta->span_count > 0u && meta->spans == NULL)
        || (meta->footnote_count > 0u && meta->footnotes == NULL)
        || (meta->image_count > 0u && meta->images == NULL)
        || (meta->text_codec != (uint8_t)IKB_CODEC_RAW && meta->text_codec != (uint8_t)IKB_CODEC_LZ4_RAW)
        || (meta->flags & ~IKC_FLAG_KNOWN_COMPAT_MASK) != 0u) {
        return IKB_ERR_INVALID_ARG;
    }

    uint64_t str_pool_total = 0ull;
    for (uint16_t i = 0u; i < meta->footnote_count; i++) {
        if (meta->footnotes[i].text_len > 0u && meta->footnotes[i].text == NULL) {
            return IKB_ERR_INVALID_ARG;
        }
        str_pool_total += (uint64_t)meta->footnotes[i].text_len;
    }

    bool any_source_missing = false;
    bool any_blob_needed    = false;
    for (uint16_t i = 0u; i < meta->image_count; i++) {
        if (meta->images[i].alt_len > 0u && meta->images[i].alt == NULL) {
            return IKB_ERR_INVALID_ARG;
        }
        str_pool_total += (uint64_t)meta->images[i].alt_len;
        if ((meta->images[i].flags & IKB_IMG_FLAG_SOURCE_MISSING) != 0u) {
            any_source_missing = true;
        }
        if (meta->images[i].pixel_fmt != (uint8_t)IKB_PIX_NONE) {
            any_blob_needed = true;
        }
    }
    if (str_pool_total > (uint64_t)UINT32_MAX) {
        return IKB_ERR_LIMIT;
    }
    if (any_blob_needed && emit_image == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    uint16_t auto_flags = (uint16_t)(meta->flags & (IKC_FLAG_PAGE_IMAGES | IKC_FLAG_TEXT_VERBATIM));
    if (meta->image_count > 0u)    auto_flags |= IKC_FLAG_HAS_IMAGES;
    if (meta->footnote_count > 0u) auto_flags |= IKC_FLAG_HAS_FOOTNOTES;
    if (meta->span_count > 0u)     auto_flags |= IKC_FLAG_HAS_SPANS;
    if (any_source_missing)        auto_flags |= IKC_FLAG_HAS_MISSING_IMAGES;

    uint16_t caller_has_mask = (uint16_t)(IKC_FLAG_HAS_IMAGES | IKC_FLAG_HAS_FOOTNOTES
                                        | IKC_FLAG_HAS_SPANS | IKC_FLAG_HAS_MISSING_IMAGES);
    if ((meta->flags & caller_has_mask) != 0u
        && (meta->flags & caller_has_mask) != (auto_flags & caller_has_mask)) {
        return IKB_ERR_FORMAT;
    }

    uint64_t tables_end_u64 = (uint64_t)IKC_HEADER_SIZE
                            + (uint64_t)meta->span_count * IKC_SPAN_ENTRY_SIZE
                            + (uint64_t)meta->footnote_count * IKC_FOOTNOTE_ENTRY_SIZE
                            + (uint64_t)meta->image_count * IKC_IMAGE_ENTRY_SIZE;
    uint64_t pool_end_u64 = tables_end_u64;
    if (str_pool_total > 0ull && !ikb_align4_u64(tables_end_u64 + str_pool_total, &pool_end_u64)) {
        return IKB_ERR_LIMIT;
    }
    if (pool_end_u64 > (uint64_t)UINT32_MAX) {
        return IKB_ERR_LIMIT;
    }

    const size_t all_tables_bytes = (size_t)(tables_end_u64 - IKC_HEADER_SIZE);
    const size_t prefix_without_pad = all_tables_bytes + (size_t)str_pool_total;
    uint8_t stack_prefix[64];
    uint8_t *prefix_buf = stack_prefix;
    bool heap_prefix = false;

    if (prefix_without_pad > sizeof(stack_prefix)) {
        if (scratch_alloc == NULL || scratch_alloc->alloc == NULL || scratch_alloc->free == NULL) {
            return IKB_ERR_INVALID_ARG;
        }
        prefix_buf = (uint8_t *)scratch_alloc->alloc(scratch_alloc->ctx, prefix_without_pad);
        if (prefix_buf == NULL) {
            return IKB_ERR_NOMEM;
        }
        heap_prefix = true;
    }

    uint32_t pool_cursor = 0u;
    uint32_t actual_utf16 = 0u;
    ikb_err_t err = ikc_write_populate_and_validate(
        meta, auto_flags, (uint32_t)pool_end_u64, prefix_buf, &pool_cursor, &actual_utf16
    );
    if (err != IKB_OK) {
        if (heap_prefix) scratch_alloc->free(scratch_alloc->ctx, prefix_buf);
        return err;
    }

    uint8_t actual_text_codec = (uint8_t)IKB_CODEC_RAW;
    const uint8_t *text_disk_ptr = (const uint8_t *)meta->text;
    uint32_t text_disk_size = meta->text_size;
    uint8_t *comp_text_buf = NULL;

    if (meta->text_codec == (uint8_t)IKB_CODEC_LZ4_RAW && meta->text_size >= 13u) {
        if (scratch_alloc == NULL || scratch_alloc->alloc == NULL || scratch_alloc->free == NULL) {
            if (heap_prefix) scratch_alloc->free(scratch_alloc->ctx, prefix_buf);
            return IKB_ERR_INVALID_ARG;
        }
        comp_text_buf = (uint8_t *)scratch_alloc->alloc(scratch_alloc->ctx, (size_t)meta->text_size);
        if (comp_text_buf == NULL) {
            if (heap_prefix) scratch_alloc->free(scratch_alloc->ctx, prefix_buf);
            return IKB_ERR_NOMEM;
        }
        size_t comp_len = 0u;
        ikb_err_t lz4_err = ikb_lz4_encode(
            (const uint8_t *)meta->text, (size_t)meta->text_size,
            comp_text_buf, (size_t)meta->text_size - 1u,
            scratch_alloc, &comp_len
        );
        if (lz4_err == IKB_OK && comp_len > 0u && comp_len < (size_t)meta->text_size) {
            actual_text_codec = (uint8_t)IKB_CODEC_LZ4_RAW;
            text_disk_ptr     = comp_text_buf;
            text_disk_size    = (uint32_t)comp_len;
        } else if (lz4_err == IKB_ERR_ABORTED) {
            scratch_alloc->free(scratch_alloc->ctx, comp_text_buf);
            comp_text_buf = NULL;
        } else {
            scratch_alloc->free(scratch_alloc->ctx, comp_text_buf);
            if (heap_prefix) scratch_alloc->free(scratch_alloc->ctx, prefix_buf);
            return lz4_err;
        }
    }

    uint64_t meta_text_size_u64 = 0ull;
    if (!ikb_align4_u64(pool_end_u64 + (uint64_t)text_disk_size, &meta_text_size_u64)
        || meta_text_size_u64 > (uint64_t)UINT32_MAX) {
        if (comp_text_buf != NULL) scratch_alloc->free(scratch_alloc->ctx, comp_text_buf);
        if (heap_prefix) scratch_alloc->free(scratch_alloc->ctx, prefix_buf);
        return IKB_ERR_LIMIT;
    }

    const uint32_t tables_end     = (uint32_t)tables_end_u64;
    const uint32_t str_pool_off   = (pool_cursor > 0u) ? tables_end : 0u;
    const uint32_t text_offset    = (uint32_t)pool_end_u64;
    const uint32_t meta_text_size = (uint32_t)meta_text_size_u64;
    static const uint8_t k_zero_pad[4] = { 0u, 0u, 0u, 0u };

    uint32_t tail_crc = 0u;
    if (pool_cursor > 0u) {
        const uint8_t *pool_wire = prefix_buf + all_tables_bytes;
        err = dst->write_at(dst->ctx, (uint64_t)str_pool_off, pool_wire, (size_t)pool_cursor);
        if (err == IKB_OK) {
            tail_crc = ikb_crc32_update(tail_crc, pool_wire, (size_t)pool_cursor);
            uint32_t pool_pad = text_offset - (str_pool_off + pool_cursor);
            if (pool_pad > 0u) {
                err = dst->write_at(dst->ctx, (uint64_t)(str_pool_off + pool_cursor), k_zero_pad, (size_t)pool_pad);
                if (err == IKB_OK) tail_crc = ikb_crc32_update(tail_crc, k_zero_pad, (size_t)pool_pad);
            }
        }
    }
    if (err == IKB_OK && text_disk_size > 0u) {
        err = dst->write_at(dst->ctx, (uint64_t)text_offset, text_disk_ptr, (size_t)text_disk_size);
        if (err == IKB_OK) {
            tail_crc = ikb_crc32_update(tail_crc, text_disk_ptr, (size_t)text_disk_size);
            uint32_t text_pad = meta_text_size - (text_offset + text_disk_size);
            if (text_pad > 0u) {
                err = dst->write_at(dst->ctx, (uint64_t)(text_offset + text_disk_size), k_zero_pad, (size_t)text_pad);
                if (err == IKB_OK) tail_crc = ikb_crc32_update(tail_crc, k_zero_pad, (size_t)text_pad);
            }
        }
    }
    if (comp_text_buf != NULL) {
        scratch_alloc->free(scratch_alloc->ctx, comp_text_buf);
    }
    if (err != IKB_OK) {
        if (heap_prefix) scratch_alloc->free(scratch_alloc->ctx, prefix_buf);
        return err;
    }

    uint8_t *imgs_wire = prefix_buf
                       + (size_t)meta->span_count * IKC_SPAN_ENTRY_SIZE
                       + (size_t)meta->footnote_count * IKC_FOOTNOTE_ENTRY_SIZE;
    uint32_t total_size = meta_text_size;
    err = ikc_write_emit_blobs(dst, meta->image_count, imgs_wire, meta_text_size, emit_image, emit_ctx, &total_size);
    if (err != IKB_OK) {
        if (heap_prefix) scratch_alloc->free(scratch_alloc->ctx, prefix_buf);
        return err;
    }

    uint32_t tables_crc = 0u;
    if (all_tables_bytes > 0u) {
        err = dst->write_at(dst->ctx, IKC_HEADER_SIZE, prefix_buf, all_tables_bytes);
        if (err == IKB_OK) {
            tables_crc = ikb_crc32(prefix_buf, all_tables_bytes);
        }
    }
    if (heap_prefix) {
        scratch_alloc->free(scratch_alloc->ctx, prefix_buf);
    }
    if (err != IKB_OK) {
        return err;
    }

    uint32_t meta_text_crc32 = 0u;
    if (meta_text_size > IKC_HEADER_SIZE) {
        meta_text_crc32 = (all_tables_bytes > 0u)
                        ? ikb_crc32_combine(tables_crc, tail_crc, (uint64_t)(meta_text_size - tables_end))
                        : tail_crc;
    }

    return ikc_write_emit_header(
        dst, meta, auto_flags, total_size, meta_text_size, text_offset, text_disk_size,
        actual_text_codec, str_pool_off, pool_cursor,
        meta->compute_utf16 ? actual_utf16 : meta->char_count_utf16,
        meta_text_crc32, out_hdr
    );
}
