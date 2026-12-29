#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "ikb/ikb_book.h"
#include "ikb/ikb_chapter.h"
#include "ikb/ikb_codec.h"
#include "ikb_stdio.h"

static const char *codec_name(uint8_t c) {
    switch (c) {
        case IKB_CODEC_RAW:      return "RAW";
        case IKB_CODEC_PACKBITS: return "PACKBITS";
        case IKB_CODEC_LZ4_RAW:  return "LZ4_RAW";
        default:                 return "UNKNOWN";
    }
}

static const char *pix_fmt_name(uint8_t f) {
    switch (f) {
        case IKB_PIX_NONE: return "NONE";
        case IKB_PIX_I1:   return "I1";
        case IKB_PIX_I2:   return "I2";
        case IKB_PIX_I4:   return "I4";
        case IKB_PIX_L8:   return "L8";
        case IKB_PIX_JPEG: return "JPEG";
        case IKB_PIX_PNG:  return "PNG";
        default:           return "UNKNOWN";
    }
}

static const char *span_kind_name(uint8_t k) {
    switch (k) {
        case IKB_SPAN_HEADING:     return "HEADING";
        case IKB_SPAN_QUOTE:       return "QUOTE";
        case IKB_SPAN_CODE_BLOCK:  return "CODE_BLOCK";
        case IKB_SPAN_ALIGN:       return "ALIGN";
        case IKB_SPAN_HR:          return "HR";
        case IKB_SPAN_BOLD:        return "BOLD";
        case IKB_SPAN_ITALIC:      return "ITALIC";
        case IKB_SPAN_UNDERLINE:   return "UNDERLINE";
        case IKB_SPAN_STRIKE:      return "STRIKE";
        case IKB_SPAN_INLINE_CODE: return "INLINE_CODE";
        case IKB_SPAN_SUP:         return "SUP";
        case IKB_SPAN_SUB:         return "SUB";
        default:                   return "EXT/RESERVED";
    }
}

static const char *meta_tag_name(uint16_t tag) {
    switch (tag) {
        case IKB_META_TITLE:       return "TITLE";
        case IKB_META_AUTHOR:      return "AUTHOR";
        case IKB_META_LANG:        return "LANG";
        case IKB_META_BOOK_ID:     return "BOOK_ID";
        case IKB_META_PUBLISHER:   return "PUBLISHER";
        case IKB_META_ISBN:        return "ISBN";
        case IKB_META_SERIES:      return "SERIES";
        case IKB_META_DESCRIPTION: return "DESCRIPTION";
        case IKB_META_SOURCE_VER:  return "SOURCE_VER";
        case IKB_META_CREATED_AT:  return "CREATED_AT";
        case IKB_META_GENERATOR:   return "GENERATOR";
        default:                   return "CUSTOM";
    }
}

static int mkdir_p(const char *dir) {
    if (dir == NULL || dir[0] == '\0') {
        return -1;
    }
    char *tmp = (char *)malloc(strlen(dir) + 1u);
    if (tmp == NULL) {
        return -1;
    }
    strcpy(tmp, dir);
    size_t len = strlen(tmp);
    if (len > 1u && tmp[len - 1u] == '/') {
        tmp[len - 1u] = '\0';
    }
    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                free(tmp);
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        free(tmp);
        return -1;
    }
    free(tmp);
    return 0;
}

static int write_pgm_p5(const char *path, uint16_t w, uint16_t h, const uint8_t *l8_pixels) {
    char hdr[64];
    int hlen = snprintf(hdr, sizeof(hdr), "P5\n%u %u\n255\n", (unsigned)w, (unsigned)h);
    if (hlen <= 0 || (size_t)hlen >= sizeof(hdr)) {
        return -1;
    }
    size_t pix_bytes = (size_t)w * (size_t)h;
    uint8_t *buf = (uint8_t *)malloc((size_t)hlen + pix_bytes);
    if (buf == NULL) {
        return -1;
    }
    memcpy(buf, hdr, (size_t)hlen);
    memcpy(buf + hlen, l8_pixels, pix_bytes);
    ikb_err_t err = ikb_atomic_write_buf(path, buf, (size_t)hlen + pix_bytes);
    free(buf);
    return (err == IKB_OK) ? 0 : -1;
}

static void format_ikc_flags(uint16_t flags, char *buf, size_t cap) {
    buf[0] = '\0';
    size_t pos = 0u;
    const struct { uint16_t bit; const char *name; } map[] = {
        { IKC_FLAG_HAS_IMAGES,         "HAS_IMAGES" },
        { IKC_FLAG_HAS_FOOTNOTES,      "HAS_FOOTNOTES" },
        { IKC_FLAG_HAS_SPANS,          "HAS_SPANS" },
        { IKC_FLAG_PAGE_IMAGES,        "PAGE_IMAGES" },
        { IKC_FLAG_TEXT_VERBATIM,      "TEXT_VERBATIM" },
        { IKC_FLAG_HAS_MISSING_IMAGES, "HAS_MISSING_IMAGES" }
    };
    for (size_t i = 0u; i < sizeof(map) / sizeof(map[0]); i++) {
        if ((flags & map[i].bit) != 0u) {
            int n = snprintf(buf + pos, cap - pos, "%s%s", (pos > 0u ? "|" : ""), map[i].name);
            if (n > 0 && pos + (size_t)n < cap) {
                pos += (size_t)n;
            }
        }
    }
    if (pos == 0u) {
        (void)snprintf(buf, cap, "NONE");
    }
}

static void format_ikb_flags(uint16_t flags, char *buf, size_t cap) {
    buf[0] = '\0';
    size_t pos = 0u;
    const struct { uint16_t bit; const char *name; } map[] = {
        { IKB_FLAG_HAS_COVER,            "HAS_COVER" },
        { IKB_FLAG_HAS_TOC,              "HAS_TOC" },
        { IKB_FLAG_PAGE_IMAGES,          "PAGE_IMAGES" },
        { IKB_FLAG_VERTICAL_RTL,         "VERTICAL_RTL" },
        { IKB_FLAG_HAS_MISSING_CHAPTERS, "HAS_MISSING_CHAPTERS" }
    };
    for (size_t i = 0u; i < sizeof(map) / sizeof(map[0]); i++) {
        if ((flags & map[i].bit) != 0u) {
            int n = snprintf(buf + pos, cap - pos, "%s%s", (pos > 0u ? "|" : ""), map[i].name);
            if (n > 0 && pos + (size_t)n < cap) {
                pos += (size_t)n;
            }
        }
    }
    if (pos == 0u) {
        (void)snprintf(buf, cap, "NONE");
    }
}

static int verify_and_extract_chapter_images(const ikc_reader_t *cr,
                                             const ikc_chapter_view_t *view,
                                             const char *extract_dir,
                                             const char *prefix) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    for (uint16_t i = 0u; i < view->image_count; i++) {
        ikb_image_info_t img;
        const char *alt = NULL;
        ikb_err_t err = ikc_view_image(view, i, &img, &alt);
        if (err != IKB_OK) {
            fprintf(stderr, "error: ikc_view_image(%u) failed: %s\n", (unsigned)i, ikb_err_str(err));
            return 1;
        }
        if (img.pixel_fmt == IKB_PIX_NONE) {
            continue;
        }

        uint8_t *blob = (uint8_t *)malloc(img.data_size);
        if (blob == NULL) {
            fprintf(stderr, "error: out of memory allocating %u B image blob\n", img.data_size);
            return 1;
        }
        err = ikc_read_image_blob(cr, &img, blob, img.data_size);
        if (err != IKB_OK) {
            fprintf(stderr, "error: image %u blob verification failed: %s\n", (unsigned)i, ikb_err_str(err));
            free(blob);
            return 1;
        }

        if (ikb_pixel_fmt_is_native((ikb_pixel_fmt_t)img.pixel_fmt)) {
            size_t l8_size = (size_t)img.enc_w * (size_t)img.enc_h;
            uint8_t *l8 = (uint8_t *)malloc(l8_size);
            if (l8 == NULL) {
                free(blob);
                return 1;
            }
            err = ikc_decode_image(cr, &img, alloc, IKB_PIX_L8, IKB_DITHER_NONE, l8, l8_size);
            if (err != IKB_OK) {
                fprintf(stderr, "error: image %u pixel decode failed: %s\n", (unsigned)i, ikb_err_str(err));
                free(l8);
                free(blob);
                return 1;
            }
            if (extract_dir != NULL) {
                char out_path[1024];
                if (prefix != NULL) {
                    (void)snprintf(out_path, sizeof(out_path), "%s/%s_img_%04u.pgm", extract_dir, prefix, (unsigned)i);
                } else {
                    (void)snprintf(out_path, sizeof(out_path), "%s/img_%04u.pgm", extract_dir, (unsigned)i);
                }
                if (write_pgm_p5(out_path, img.enc_w, img.enc_h, l8) != 0) {
                    fprintf(stderr, "error: failed to write %s\n", out_path);
                    free(l8);
                    free(blob);
                    return 1;
                }
            }
            free(l8);
        } else if (extract_dir != NULL) {
            const char *ext = (img.pixel_fmt == IKB_PIX_JPEG) ? "jpg" : "png";
            char out_path[1024];
            if (prefix != NULL) {
                (void)snprintf(out_path, sizeof(out_path), "%s/%s_img_%04u.%s", extract_dir, prefix, (unsigned)i, ext);
            } else {
                (void)snprintf(out_path, sizeof(out_path), "%s/img_%04u.%s", extract_dir, (unsigned)i, ext);
            }
            if (ikb_atomic_write_buf(out_path, blob, img.data_size) != IKB_OK) {
                fprintf(stderr, "error: failed to write %s\n", out_path);
                free(blob);
                return 1;
            }
        }
        free(blob);
    }
    return 0;
}

static int inspect_ikc_file(const ikb_io_t *io, const char *path, bool verify, const char *extract_dir) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikc_reader_t cr;
    ikb_err_t err = ikc_open(&cr, io, NULL);
    if (err != IKB_OK) {
        fprintf(stderr, "error: ikc_open(%s) failed: %s\n", path, ikb_err_str(err));
        return 1;
    }

    char fstr[128];
    format_ikc_flags(cr.hdr.flags, fstr, sizeof(fstr));
    double ratio = (cr.hdr.text_raw_size > 0u)
                 ? (100.0 * (double)cr.hdr.text_disk_size / (double)cr.hdr.text_raw_size)
                 : 100.0;

    printf("=== IKC1 Chapter: %s ===\n", path);
    printf("  version         : %u\n", (unsigned)cr.hdr.version);
    printf("  flags           : 0x%04X (%s)\n", (unsigned)cr.hdr.flags, fstr);
    printf("  chapter_uid     : %u\n", cr.hdr.chapter_uid);
    printf("  total_size      : %u B\n", cr.hdr.total_size);
    printf("  meta_text_size  : %u B\n", cr.hdr.meta_text_size);
    printf("  text_offset     : %u\n", cr.hdr.text_offset);
    printf("  text_size       : %u B disk / %u B raw (%s, %.1f%%)\n",
           cr.hdr.text_disk_size, cr.hdr.text_raw_size, codec_name(cr.hdr.text_codec), ratio);
    printf("  counts          : spans=%u, footnotes=%u, images=%u\n",
           cr.hdr.span_count, (unsigned)cr.hdr.footnote_count, (unsigned)cr.hdr.image_count);
    printf("  str_pool        : offset=%u, size=%u B\n", cr.hdr.str_pool_offset, cr.hdr.str_pool_size);
    printf("  char_count_utf16: %u\n", cr.hdr.char_count_utf16);
    printf("  CRCs            : header=0x%08X, meta_text=0x%08X\n",
           cr.hdr.header_crc32, cr.hdr.meta_text_crc32);

    void *owner = NULL;
    ikc_chapter_view_t view;
    err = ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view);
    if (err != IKB_OK) {
        fprintf(stderr, "error: ikc_load_meta_and_text(%s) failed: %s\n", path, ikb_err_str(err));
        return 1;
    }

    for (uint32_t i = 0u; i < view.span_count && i < 32u; i++) {
        ikb_span_t sp;
        (void)ikc_view_span(&view, i, &sp);
        printf("  [Span %u] off=%u len=%u kind=%u(%s) arg=%u\n",
               i, sp.text_offset, sp.length, (unsigned)sp.kind, span_kind_name(sp.kind), (unsigned)sp.arg);
    }
    for (uint16_t i = 0u; i < view.footnote_count; i++) {
        ikb_footnote_t fn;
        const char *ftxt = NULL;
        (void)ikc_view_footnote(&view, i, &fn, &ftxt);
        printf("  [Footnote %u] off=%u text=\"%.*s\"\n",
               (unsigned)i, fn.text_offset, (int)fn.str_len, ftxt);
    }
    for (uint16_t i = 0u; i < view.image_count; i++) {
        ikb_image_info_t img;
        const char *alt = NULL;
        (void)ikc_view_image(&view, i, &img, &alt);
        double iratio = (img.raw_size > 0u) ? (100.0 * (double)img.data_size / (double)img.raw_size) : 0.0;
        printf("  [Image %u] off=%u enc=%ux%u orig=%ux%u fmt=%s codec=%s flags=0x%04X disk=%u/raw=%u (%.1f%%) alt=\"%.*s\"\n",
               (unsigned)i, img.text_offset, (unsigned)img.enc_w, (unsigned)img.enc_h,
               (unsigned)img.orig_w, (unsigned)img.orig_h,
               pix_fmt_name(img.pixel_fmt), codec_name(img.codec), (unsigned)img.flags,
               img.data_size, img.raw_size, iratio, (int)img.alt_len, alt);
    }

    if (extract_dir != NULL) {
        if (mkdir_p(extract_dir) != 0) {
            fprintf(stderr, "error: cannot create directory %s\n", extract_dir);
            alloc->free(alloc->ctx, owner);
            return 1;
        }
        char summary_path[1024];
        char text_path[1024];
        (void)snprintf(summary_path, sizeof(summary_path), "%s/summary.txt", extract_dir);
        (void)snprintf(text_path, sizeof(text_path), "%s/text.utf8.txt", extract_dir);

        char summary_buf[512];
        int slen = snprintf(summary_buf, sizeof(summary_buf),
                            "format=IKC1\nchapter_uid=%u\nflags=0x%04X (%s)\ntext_raw_size=%u\nspans=%u\nfootnotes=%u\nimages=%u\n",
                            cr.hdr.chapter_uid, (unsigned)cr.hdr.flags, fstr,
                            cr.hdr.text_raw_size, cr.hdr.span_count,
                            (unsigned)cr.hdr.footnote_count, (unsigned)cr.hdr.image_count);
        if (slen < 0 || ikb_atomic_write_buf(summary_path, summary_buf, (size_t)slen) != IKB_OK
            || ikb_atomic_write_buf(text_path, view.text, view.text_size) != IKB_OK) {
            fprintf(stderr, "error: failed to write extracted text files in %s\n", extract_dir);
            alloc->free(alloc->ctx, owner);
            return 1;
        }
    }

    if (verify || extract_dir != NULL) {
        if (verify_and_extract_chapter_images(&cr, &view, extract_dir, NULL) != 0) {
            alloc->free(alloc->ctx, owner);
            return 1;
        }
    }

    alloc->free(alloc->ctx, owner);
    if (verify) {
        printf("  VERIFY: OK\n");
    }
    return 0;
}

typedef struct {
    FILE *summary_fp;
} meta_print_ctx_t;

static bool print_meta_cb(uint16_t tag, const uint8_t *val, uint16_t slice_len,
                          uint16_t total_len, bool truncated, void *ctx_ptr) {
    meta_print_ctx_t *mc = (meta_print_ctx_t *)ctx_ptr;
    (void)total_len;
    (void)truncated;
    if (tag == IKB_META_CREATED_AT && slice_len == 8u) {
        uint64_t ts = (uint64_t)val[0] | ((uint64_t)val[1] << 8) | ((uint64_t)val[2] << 16) | ((uint64_t)val[3] << 24)
                    | ((uint64_t)val[4] << 32) | ((uint64_t)val[5] << 40) | ((uint64_t)val[6] << 48) | ((uint64_t)val[7] << 56);
        printf("    0x%04X %-12s: %" PRIu64 "\n", (unsigned)tag, meta_tag_name(tag), ts);
        if (mc != NULL && mc->summary_fp != NULL) {
            fprintf(mc->summary_fp, "meta.%s=%" PRIu64 "\n", meta_tag_name(tag), ts);
        }
    } else if ((tag >= IKB_META_TITLE && tag <= IKB_META_SOURCE_VER) || tag == IKB_META_GENERATOR) {
        printf("    0x%04X %-12s: %.*s\n", (unsigned)tag, meta_tag_name(tag), (int)slice_len, (const char *)val);
        if (mc != NULL && mc->summary_fp != NULL) {
            fprintf(mc->summary_fp, "meta.%s=%.*s\n", meta_tag_name(tag), (int)slice_len, (const char *)val);
        }
    } else {
        printf("    0x%04X %-12s: <%u bytes>\n", (unsigned)tag, meta_tag_name(tag), (unsigned)slice_len);
    }
    return true;
}

typedef struct {
    const ikb_reader_t *br;
    ikb_toc_entry_t    *entries;
    uint32_t            cap;
} toc_collect_ctx_t;

static bool print_toc_cb(uint32_t toc_index, const ikb_toc_entry_t *entry,
                         const char *title, uint16_t slice_len, bool truncated, void *ctx_ptr) {
    (void)truncated;
    toc_collect_ctx_t *tc = (toc_collect_ctx_t *)ctx_ptr;
    ikb_chapter_entry_t ce;
    bool missing = false;
    if (ikb_get_chapter_entry(tc->br, entry->chapter_index, &ce) == IKB_OK) {
        missing = ikb_chapter_entry_is_missing(&ce);
    }
    printf("    [%u] %*s%.*s -> ch=%u+%u%s\n",
           toc_index, (int)(entry->level * 2u), "",
           (int)slice_len, title, entry->chapter_index, entry->text_offset,
           missing ? " [MISSING]" : "");
    if (tc->entries != NULL && toc_index < tc->cap) {
        tc->entries[toc_index] = *entry;
    }
    return true;
}

static bool verify_section_pad_zero(const ikb_io_t *io, uint64_t sec_off, uint32_t sec_size, uint64_t file_size) {
    if (sec_size == 0u) {
        return true;
    }
    uint64_t end = sec_off + (uint64_t)sec_size;
    uint64_t aligned = (end + 3ull) & ~3ull;
    if (aligned > file_size) {
        return false;
    }
    size_t pad_len = (size_t)(aligned - end);
    if (pad_len == 0u) {
        return true;
    }
    uint8_t pad[4];
    if (io->read_at(io->ctx, end, pad, pad_len) != IKB_OK) {
        return false;
    }
    for (size_t i = 0u; i < pad_len; i++) {
        if (pad[i] != 0u) {
            return false;
        }
    }
    return true;
}

static int inspect_ikb_file(const ikb_io_t *io, const char *path, bool verify, const char *extract_dir) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_reader_t br;
    ikb_err_t err = ikb_open(&br, io, NULL);
    if (err != IKB_OK) {
        fprintf(stderr, "error: ikb_open(%s) failed: %s\n", path, ikb_err_str(err));
        return 1;
    }

    char fstr[128];
    format_ikb_flags(br.hdr.flags, fstr, sizeof(fstr));

    printf("=== IKB1 Book: %s ===\n", path);
    printf("  version       : %u\n", (unsigned)br.hdr.version);
    printf("  flags         : 0x%04X (%s)\n", (unsigned)br.hdr.flags, fstr);
    printf("  file_size     : %" PRIu64 " B\n", br.hdr.file_size);
    printf("  chapter_count : %u\n", br.hdr.chapter_count);
    printf("  toc_count     : %u\n", br.hdr.toc_count);
    printf("  meta          : off=%" PRIu64 " size=%u crc=0x%08X\n",
           br.hdr.meta_offset, br.hdr.meta_size, br.hdr.meta_crc32);
    printf("  cover         : off=%" PRIu64 " size=%u crc=0x%08X\n",
           br.hdr.cover_offset, br.hdr.cover_size, br.hdr.cover_crc32);
    printf("  toc           : off=%" PRIu64 " size=%u crc=0x%08X\n",
           br.hdr.toc_offset, br.hdr.toc_size, br.hdr.toc_crc32);
    printf("  index         : off=%" PRIu64 " size=%u crc=0x%08X\n",
           br.hdr.index_offset, br.hdr.index_size, br.hdr.index_crc32);
    printf("  header_crc32  : 0x%08X\n", br.hdr.header_crc32);

    FILE *summary_fp = NULL;
    char summary_tmp[1024];
    char summary_dst[1024];
    if (extract_dir != NULL) {
        if (mkdir_p(extract_dir) != 0) {
            fprintf(stderr, "error: cannot create directory %s\n", extract_dir);
            return 1;
        }
        (void)snprintf(summary_dst, sizeof(summary_dst), "%s/summary.txt", extract_dir);
        (void)snprintf(summary_tmp, sizeof(summary_tmp), "%s/summary.txt.tmp", extract_dir);
        summary_fp = fopen(summary_tmp, "wb");
        if (summary_fp == NULL) {
            fprintf(stderr, "error: cannot open %s\n", summary_tmp);
            return 1;
        }
        fprintf(summary_fp, "format=IKB1\nfile_size=%" PRIu64 "\nflags=0x%04X (%s)\nchapters=%u\ntoc=%u\n",
                br.hdr.file_size, (unsigned)br.hdr.flags, fstr, br.hdr.chapter_count, br.hdr.toc_count);
    }

    if (verify) {
        if (!verify_section_pad_zero(io, br.hdr.meta_offset, br.hdr.meta_size, br.hdr.file_size)
            || !verify_section_pad_zero(io, br.hdr.cover_offset, br.hdr.cover_size, br.hdr.file_size)
            || !verify_section_pad_zero(io, br.hdr.toc_offset, br.hdr.toc_size, br.hdr.file_size)) {
            fprintf(stderr, "error: non-zero alignment padding in book sections\n");
            if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
            return 1;
        }
    }

    printf("  Metadata:\n");
    meta_print_ctx_t mctx = { summary_fp };
    err = ikb_read_meta(&br, alloc, print_meta_cb, &mctx);
    if (err != IKB_OK) {
        fprintf(stderr, "error: ikb_read_meta failed: %s\n", ikb_err_str(err));
        if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
        return 1;
    }

    if ((br.hdr.flags & IKB_FLAG_HAS_COVER) != 0u) {
        ikb_cover_hdr_t chdr;
        uint32_t cblob_len = br.hdr.cover_size - IKB_COVER_HEADER_SIZE;
        uint8_t *cblob = (uint8_t *)malloc(cblob_len);
        if (cblob == NULL) {
            if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
            return 1;
        }
        err = ikb_read_cover(&br, &chdr, cblob, cblob_len);
        if (err != IKB_OK) {
            fprintf(stderr, "error: ikb_read_cover failed: %s\n", ikb_err_str(err));
            free(cblob);
            if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
            return 1;
        }
        printf("  Cover: enc=%ux%u orig=%ux%u fmt=%s codec=%s flags=0x%04X payload=%u B\n",
               (unsigned)chdr.enc_w, (unsigned)chdr.enc_h,
               (unsigned)chdr.orig_w, (unsigned)chdr.orig_h,
               pix_fmt_name(chdr.pixel_fmt), codec_name(chdr.codec),
               (unsigned)chdr.flags, chdr.data_size);

        if (verify || extract_dir != NULL) {
            if (ikb_pixel_fmt_is_native((ikb_pixel_fmt_t)chdr.pixel_fmt)) {
                size_t l8_sz = (size_t)chdr.enc_w * (size_t)chdr.enc_h;
                uint8_t *l8 = (uint8_t *)malloc(l8_sz);
                if (l8 == NULL) {
                    free(cblob);
                    if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
                    return 1;
                }
                err = ikb_decode_cover(&br, alloc, IKB_PIX_L8, IKB_DITHER_NONE, NULL, l8, l8_sz);
                if (err != IKB_OK) {
                    fprintf(stderr, "error: ikb_decode_cover failed: %s\n", ikb_err_str(err));
                    free(l8);
                    free(cblob);
                    if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
                    return 1;
                }
                if (extract_dir != NULL) {
                    char cpath[1024];
                    (void)snprintf(cpath, sizeof(cpath), "%s/cover.pgm", extract_dir);
                    if (write_pgm_p5(cpath, chdr.enc_w, chdr.enc_h, l8) != 0) {
                        fprintf(stderr, "error: failed to write %s\n", cpath);
                        free(l8);
                        free(cblob);
                        if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
                        return 1;
                    }
                }
                free(l8);
            } else if (extract_dir != NULL) {
                const char *ext = (chdr.pixel_fmt == IKB_PIX_JPEG) ? "jpg" : "png";
                char cpath[1024];
                (void)snprintf(cpath, sizeof(cpath), "%s/cover.%s", extract_dir, ext);
                if (ikb_atomic_write_buf(cpath, cblob, cblob_len) != IKB_OK) {
                    fprintf(stderr, "error: failed to write %s\n", cpath);
                    free(cblob);
                    if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
                    return 1;
                }
            }
        }
        free(cblob);
    }

    err = verify ? ikb_verify_index_uids(&br, alloc) : ikb_verify_index(&br);
    if (err != IKB_OK) {
        fprintf(stderr, "error: index verification failed: %s\n", ikb_err_str(err));
        if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
        return 1;
    }

    ikb_toc_entry_t *toc_entries = NULL;
    if (br.hdr.toc_count > 0u) {
        if (verify) {
            toc_entries = (ikb_toc_entry_t *)calloc(br.hdr.toc_count, sizeof(ikb_toc_entry_t));
            if (toc_entries == NULL) {
                if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
                return 1;
            }
        }
        printf("  TOC (%u entries):\n", br.hdr.toc_count);
        toc_collect_ctx_t tctx = { &br, toc_entries, br.hdr.toc_count };
        err = ikb_read_toc(&br, alloc, print_toc_cb, &tctx);
        if (err != IKB_OK) {
            fprintf(stderr, "error: ikb_read_toc failed: %s\n", ikb_err_str(err));
            free(toc_entries);
            if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
            return 1;
        }
    }

    printf("  Chapters (%u):\n", br.hdr.chapter_count);
    uint64_t sum_raw_text = 0ull;
    uint64_t sum_disk_ch  = 0ull;

    for (uint32_t c = 0u; c < br.hdr.chapter_count; c++) {
        ikb_chapter_entry_t ce;
        err = ikb_get_chapter_entry(&br, c, &ce);
        if (err != IKB_OK) {
            fprintf(stderr, "error: ikb_get_chapter_entry(%u) failed: %s\n", c, ikb_err_str(err));
            free(toc_entries);
            if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
            return 1;
        }
        if (ikb_chapter_entry_is_missing(&ce)) {
            printf("    [%u] uid=%u MISSING (expected_text=%u B)\n", c, ce.chapter_uid, ce.text_raw_size);
            if (summary_fp != NULL) {
                fprintf(summary_fp, "chapter.%u=MISSING(uid=%u,expected=%u)\n", c, ce.chapter_uid, ce.text_raw_size);
            }
            if (verify) {
                ikc_reader_t dummy;
                if (ikb_open_chapter(&br, c, &dummy) != IKB_ERR_NOT_FOUND) {
                    fprintf(stderr, "error: missing chapter %u did not return IKB_ERR_NOT_FOUND\n", c);
                    free(toc_entries);
                    if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
                    return 1;
                }
            }
            continue;
        }

        sum_raw_text += ce.text_raw_size;
        sum_disk_ch  += ce.size;
        printf("    [%u] uid=%u off=%" PRIu64 " size=%u text_raw=%u utf16=%u imgs=%u flags=0x%04X\n",
               c, ce.chapter_uid, ce.offset, ce.size, ce.text_raw_size,
               ce.char_count_utf16, (unsigned)ce.image_count, (unsigned)ce.flags);
        if (summary_fp != NULL) {
            fprintf(summary_fp, "chapter.%u=uid:%u,size:%u,text_raw:%u,images:%u\n",
                    c, ce.chapter_uid, ce.size, ce.text_raw_size, (unsigned)ce.image_count);
        }

        if (verify || extract_dir != NULL) {
            ikc_reader_t cr;
            err = ikb_open_chapter(&br, c, &cr);
            if (err != IKB_OK) {
                fprintf(stderr, "error: ikb_open_chapter(%u) failed: %s\n", c, ikb_err_str(err));
                free(toc_entries);
                if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
                return 1;
            }
            void *owner = NULL;
            ikc_chapter_view_t view;
            err = ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view);
            if (err != IKB_OK) {
                fprintf(stderr, "error: chapter %u load_meta_and_text failed: %s\n", c, ikb_err_str(err));
                free(toc_entries);
                if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
                return 1;
            }

            /* Verify TOC text_offset codepoint boundary inside decompressed chapter text */
            if (verify && toc_entries != NULL) {
                const uint8_t *tu8 = (const uint8_t *)view.text;
                for (uint32_t t = 0u; t < br.hdr.toc_count; t++) {
                    if (toc_entries[t].chapter_index == c) {
                        uint32_t toff = toc_entries[t].text_offset;
                        if (toff > view.text_size || (toff < view.text_size && (tu8[toff] & 0xC0u) == 0x80u)) {
                            fprintf(stderr, "error: TOC[%u] text_offset %u is not on UTF-8 codepoint boundary\n", t, toff);
                            alloc->free(alloc->ctx, owner);
                            free(toc_entries);
                            if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
                            return 1;
                        }
                    }
                }
            }

            char prefix[64];
            (void)snprintf(prefix, sizeof(prefix), "ch_%04u_uid%u", c, ce.chapter_uid);
            if (extract_dir != NULL) {
                char tpath[1024];
                (void)snprintf(tpath, sizeof(tpath), "%s/%s.txt", extract_dir, prefix);
                if (ikb_atomic_write_buf(tpath, view.text, view.text_size) != IKB_OK) {
                    fprintf(stderr, "error: failed to write %s\n", tpath);
                    alloc->free(alloc->ctx, owner);
                    free(toc_entries);
                    if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
                    return 1;
                }
            }

            if (verify_and_extract_chapter_images(&cr, &view, extract_dir, prefix) != 0) {
                alloc->free(alloc->ctx, owner);
                free(toc_entries);
                if (summary_fp != NULL) { fclose(summary_fp); remove(summary_tmp); }
                return 1;
            }
            alloc->free(alloc->ctx, owner);
        }
    }

    free(toc_entries);
    if (summary_fp != NULL) {
        fclose(summary_fp);
        if (rename(summary_tmp, summary_dst) != 0) {
            remove(summary_tmp);
            fprintf(stderr, "error: failed to finalize %s\n", summary_dst);
            return 1;
        }
    }

    printf("  Totals: embedded_chapters_disk=%" PRIu64 " B, raw_text=%" PRIu64 " B\n",
           sum_disk_ch, sum_raw_text);
    if (verify) {
        printf("  VERIFY: OK\n");
    }
    return 0;
}

static void print_usage(const char *prog) {
    fprintf(stderr, "Usage: %s <file.ikb|file.ikc> [--verify] [--extract <dir>]\n", prog);
}

int main(int argc, char **argv) {
    const char *input_path  = NULL;
    const char *extract_dir = NULL;
    bool verify = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--verify") == 0) {
            verify = true;
        } else if (strcmp(argv[i], "--extract") == 0) {
            if (i + 1 >= argc) {
                print_usage(argv[0]);
                return 2;
            }
            extract_dir = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "error: unknown option '%s'\n", argv[i]);
            print_usage(argv[0]);
            return 2;
        } else if (input_path == NULL) {
            input_path = argv[i];
        } else {
            fprintf(stderr, "error: unexpected positional argument '%s'\n", argv[i]);
            print_usage(argv[0]);
            return 2;
        }
    }

    if (input_path == NULL) {
        print_usage(argv[0]);
        return 2;
    }

    ikb_stdio_file_t st;
    ikb_io_t io;
    ikb_err_t err = ikb_stdio_open_read(&st, input_path, &io);
    if (err != IKB_OK) {
        fprintf(stderr, "error: cannot open '%s': %s\n", input_path, ikb_err_str(err));
        return 1;
    }

    uint8_t magic[4];
    err = io.read_at(io.ctx, 0ull, magic, 4u);
    if (err != IKB_OK) {
        fprintf(stderr, "error: cannot read magic from '%s': %s\n", input_path, ikb_err_str(err));
        ikb_stdio_close(&st);
        return 1;
    }

    int rc = 1;
    if (memcmp(magic, "IKC1", 4u) == 0) {
        rc = inspect_ikc_file(&io, input_path, verify, extract_dir);
    } else if (memcmp(magic, "IKB1", 4u) == 0) {
        rc = inspect_ikb_file(&io, input_path, verify, extract_dir);
    } else {
        fprintf(stderr, "error: unrecognized magic in '%s' (expected IKB1 or IKC1)\n", input_path);
    }

    ikb_stdio_close(&st);
    return rc;
}
