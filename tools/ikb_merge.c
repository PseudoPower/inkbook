#include <ctype.h>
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

static uint8_t *slurp_file(const char *path, size_t *out_size) {
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return NULL;
    }
    if (fseeko(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    off_t sz = ftello(fp);
    if (sz < 0 || fseeko(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz == 0u ? 1u : (size_t)sz);
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    if (sz > 0 && fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_size = (size_t)sz;
    return buf;
}

/* Probe PNG IHDR dimensions */
static bool probe_png_size(const uint8_t *data, size_t len, uint16_t *out_w, uint16_t *out_h) {
    static const uint8_t k_sig[8] = { 0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    if (len < 24u || memcmp(data, k_sig, 8u) != 0 || memcmp(data + 12u, "IHDR", 4u) != 0) {
        return false;
    }
    uint32_t w = ((uint32_t)data[16] << 24) | ((uint32_t)data[17] << 16) | ((uint32_t)data[18] << 8) | (uint32_t)data[19];
    uint32_t h = ((uint32_t)data[20] << 24) | ((uint32_t)data[21] << 16) | ((uint32_t)data[22] << 8) | (uint32_t)data[23];
    if (w == 0u || h == 0u || w > 65535u || h > 65535u) {
        return false;
    }
    *out_w = (uint16_t)w;
    *out_h = (uint16_t)h;
    return true;
}

/* Probe JPEG SOFn dimensions */
static bool probe_jpeg_size(const uint8_t *data, size_t len, uint16_t *out_w, uint16_t *out_h) {
    if (len < 4u || data[0] != 0xFFu || data[1] != 0xD8u) {
        return false;
    }
    size_t pos = 2u;
    while (pos + 1u < len) {
        if (data[pos] != 0xFFu) {
            pos++;
            continue;
        }
        while (pos < len && data[pos] == 0xFFu) {
            pos++;
        }
        if (pos >= len) {
            break;
        }
        uint8_t marker = data[pos++];
        if (marker == 0xD9u || marker == 0xDAu) {
            break;
        }
        if (marker == 0x01u || (marker >= 0xD0u && marker <= 0xD7u)) {
            continue;
        }
        if (pos + 2u > len) {
            return false;
        }
        uint16_t seg_len = (uint16_t)(((uint16_t)data[pos] << 8) | (uint16_t)data[pos + 1u]);
        if (seg_len < 2u || pos + (size_t)seg_len > len) {
            return false;
        }
        bool is_sof = (marker >= 0xC0u && marker <= 0xCFu
                       && marker != 0xC4u && marker != 0xC8u && marker != 0xCCu);
        if (is_sof) {
            if (seg_len < 7u) {
                return false;
            }
            uint16_t h = (uint16_t)(((uint16_t)data[pos + 3u] << 8) | (uint16_t)data[pos + 4u]);
            uint16_t w = (uint16_t)(((uint16_t)data[pos + 5u] << 8) | (uint16_t)data[pos + 6u]);
            if (w == 0u || h == 0u) {
                return false;
            }
            *out_w = w;
            *out_h = h;
            return true;
        }
        pos += (size_t)seg_len;
    }
    return false;
}

/* Parse binary P5 PGM into I4 (LZ4/PackBits/RAW best) cover */
static bool skip_pgm_ws_comments(const uint8_t *data, size_t len, size_t *pos) {
    while (*pos < len) {
        if (data[*pos] == (uint8_t)'#') {
            while (*pos < len && data[*pos] != (uint8_t)'\n') {
                (*pos)++;
            }
        } else if (isspace((int)data[*pos])) {
            (*pos)++;
        } else {
            return true;
        }
    }
    return false;
}

static bool parse_pgm_u32(const uint8_t *data, size_t len, size_t *pos, uint32_t *out_val) {
    if (!skip_pgm_ws_comments(data, len, pos)) {
        return false;
    }
    if (*pos >= len || !isdigit((int)data[*pos])) {
        return false;
    }
    uint64_t v = 0ull;
    while (*pos < len && isdigit((int)data[*pos])) {
        v = v * 10ull + (uint64_t)(data[*pos] - (uint8_t)'0');
        if (v > 65535ull) {
            return false;
        }
        (*pos)++;
    }
    *out_val = (uint32_t)v;
    return true;
}

static int load_cover_file(const char *path, ikb_cover_input_t *out_cover, uint8_t **out_owned_buf) {
    size_t fsize = 0u;
    uint8_t *raw = slurp_file(path, &fsize);
    if (raw == NULL || fsize == 0u) {
        free(raw);
        return -1;
    }

    memset(out_cover, 0, sizeof(*out_cover));
    uint16_t w = 0u;
    uint16_t h = 0u;

    if (probe_png_size(raw, fsize, &w, &h)) {
        out_cover->orig_w    = w;
        out_cover->orig_h    = h;
        out_cover->enc_w     = w;
        out_cover->enc_h     = h;
        out_cover->stride    = 0u;
        out_cover->pixel_fmt = IKB_PIX_PNG;
        out_cover->codec     = IKB_CODEC_RAW;
        out_cover->data      = raw;
        out_cover->data_size = (uint32_t)fsize;
        *out_owned_buf       = raw;
        return 0;
    }

    if (probe_jpeg_size(raw, fsize, &w, &h)) {
        out_cover->orig_w    = w;
        out_cover->orig_h    = h;
        out_cover->enc_w     = w;
        out_cover->enc_h     = h;
        out_cover->stride    = 0u;
        out_cover->pixel_fmt = IKB_PIX_JPEG;
        out_cover->codec     = IKB_CODEC_RAW;
        out_cover->data      = raw;
        out_cover->data_size = (uint32_t)fsize;
        *out_owned_buf       = raw;
        return 0;
    }

    /* Binary P5 PGM */
    if (fsize > 7u && raw[0] == (uint8_t)'P' && raw[1] == (uint8_t)'5' && isspace((int)raw[2])) {
        size_t pos = 2u;
        uint32_t pw = 0u, ph = 0u, maxv = 0u;
        if (!parse_pgm_u32(raw, fsize, &pos, &pw)
            || !parse_pgm_u32(raw, fsize, &pos, &ph)
            || !parse_pgm_u32(raw, fsize, &pos, &maxv)
            || pw == 0u || ph == 0u || maxv != 255u
            || pos >= fsize || !isspace((int)raw[pos])) {
            free(raw);
            return -1;
        }
        pos++; /* single whitespace byte after maxval */
        size_t l8_bytes = (size_t)pw * (size_t)ph;
        if (fsize - pos < l8_bytes) {
            free(raw);
            return -1;
        }

        uint16_t i4_stride = 0u;
        (void)ikb_pixel_calc_stride(IKB_PIX_I4, (uint16_t)pw, &i4_stride);
        size_t i4_raw_size = (size_t)i4_stride * (size_t)ph;
        uint8_t *i4_buf = (uint8_t *)malloc(i4_raw_size);
        if (i4_buf == NULL) {
            free(raw);
            return -1;
        }
        (void)ikb_pixel_convert(
            raw + pos, (uint16_t)pw, IKB_PIX_L8,
            i4_buf, i4_stride, IKB_PIX_I4,
            (uint16_t)pw, (uint16_t)ph, IKB_DITHER_NONE, NULL
        );
        free(raw);

        /* Choose smaller of LZ4_RAW and RAW */
        uint8_t *best_buf = i4_buf;
        size_t best_size  = i4_raw_size;
        uint8_t best_codec = IKB_CODEC_RAW;

        if (i4_raw_size >= 13u) {
            uint8_t *lz4_buf = (uint8_t *)malloc(i4_raw_size);
            size_t lz4_len = 0u;
            if (lz4_buf != NULL
                && ikb_lz4_encode(i4_buf, i4_raw_size, lz4_buf, i4_raw_size - 1u, ikb_stdio_alloc_ptr(), &lz4_len) == IKB_OK
                && lz4_len < best_size) {
                free(best_buf);
                best_buf   = lz4_buf;
                best_size  = lz4_len;
                best_codec = IKB_CODEC_LZ4_RAW;
            } else {
                free(lz4_buf);
            }
        }

        out_cover->orig_w    = (uint16_t)pw;
        out_cover->orig_h    = (uint16_t)ph;
        out_cover->enc_w     = (uint16_t)pw;
        out_cover->enc_h     = (uint16_t)ph;
        out_cover->stride    = i4_stride;
        out_cover->pixel_fmt = IKB_PIX_I4;
        out_cover->codec     = best_codec;
        out_cover->data      = best_buf;
        out_cover->data_size = (uint32_t)best_size;
        *out_owned_buf       = best_buf;
        return 0;
    }

    free(raw);
    return -1;
}

typedef struct {
    bool        is_missing;
    const char *ikc_path;
    uint32_t    missing_uid;
    uint32_t    missing_size;
} pack_chapter_item_t;

static bool parse_u32_str(const char *s, uint32_t *out) {
    if (s == NULL || *s == '\0') {
        return false;
    }
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v > 0xFFFFFFFFul) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool parse_u64_str(const char *s, uint64_t *out) {
    if (s == NULL || *s == '\0') {
        return false;
    }
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = (uint64_t)v;
    return true;
}

/* Parse <uid>[:<expected_size>] */
static bool parse_missing_spec(const char *spec, uint32_t *out_uid, uint32_t *out_size) {
    const char *colon = strchr(spec, ':');
    if (colon == NULL) {
        *out_size = 0u;
        return parse_u32_str(spec, out_uid);
    }
    size_t ulen = (size_t)(colon - spec);
    if (ulen == 0u || ulen >= 32u) {
        return false;
    }
    char ubuf[32];
    memcpy(ubuf, spec, ulen);
    ubuf[ulen] = '\0';
    return parse_u32_str(ubuf, out_uid) && parse_u32_str(colon + 1, out_size);
}

/* Parse <chapter_index>:<text_offset>:<level>:<title> */
static bool parse_toc_spec(const char *spec, ikb_toc_input_t *out) {
    const char *c1 = strchr(spec, ':');
    if (c1 == NULL) return false;
    const char *c2 = strchr(c1 + 1, ':');
    if (c2 == NULL) return false;
    const char *c3 = strchr(c2 + 1, ':');
    if (c3 == NULL) return false;

    char b1[32], b2[32], b3[32];
    size_t l1 = (size_t)(c1 - spec);
    size_t l2 = (size_t)(c2 - (c1 + 1));
    size_t l3 = (size_t)(c3 - (c2 + 1));
    if (l1 == 0u || l1 >= sizeof(b1) || l2 == 0u || l2 >= sizeof(b2) || l3 == 0u || l3 >= sizeof(b3)) {
        return false;
    }
    memcpy(b1, spec, l1); b1[l1] = '\0';
    memcpy(b2, c1 + 1, l2); b2[l2] = '\0';
    memcpy(b3, c2 + 1, l3); b3[l3] = '\0';

    uint32_t ch_idx = 0u, toff = 0u, lvl = 0u;
    if (!parse_u32_str(b1, &ch_idx) || !parse_u32_str(b2, &toff) || !parse_u32_str(b3, &lvl) || lvl > 255u) {
        return false;
    }
    const char *title = c3 + 1;
    size_t tlen = strlen(title);
    if (tlen > 65535u) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->chapter_index = ch_idx;
    out->text_offset   = toff;
    out->title         = title;
    out->title_len     = (uint16_t)tlen;
    out->level         = (uint8_t)lvl;
    return true;
}

static int run_split_mode(const char *book_path, const char *out_dir) {
    if (book_path == NULL || out_dir == NULL) {
        fprintf(stderr, "error: --split requires <book.ikb> and --out-dir <dir>\n");
        return 2;
    }
    if (mkdir_p(out_dir) != 0) {
        fprintf(stderr, "error: cannot create directory '%s'\n", out_dir);
        return 1;
    }

    ikb_stdio_file_t st;
    ikb_io_t io;
    ikb_err_t err = ikb_stdio_open_read(&st, book_path, &io);
    if (err != IKB_OK) {
        fprintf(stderr, "error: cannot open '%s': %s\n", book_path, ikb_err_str(err));
        return 1;
    }

    ikb_reader_t br;
    err = ikb_open(&br, &io, NULL);
    if (err == IKB_OK) {
        err = ikb_verify_index_uids(&br, ikb_stdio_alloc_ptr());
    }
    if (err != IKB_OK) {
        fprintf(stderr, "error: invalid book '%s': %s\n", book_path, ikb_err_str(err));
        ikb_stdio_close(&st);
        return 1;
    }

    uint8_t copy_buf[4096];
    uint32_t split_count = 0u;

    for (uint32_t i = 0u; i < br.hdr.chapter_count; i++) {
        ikb_chapter_entry_t ce;
        err = ikb_get_chapter_entry(&br, i, &ce);
        if (err != IKB_OK) {
            fprintf(stderr, "error: chapter entry %u failed: %s\n", i, ikb_err_str(err));
            ikb_stdio_close(&st);
            return 1;
        }
        if (ikb_chapter_entry_is_missing(&ce)) {
            continue;
        }

        /* Verify embedded chapter header & mirrored fields before slicing */
        ikc_reader_t cr;
        err = ikb_open_chapter(&br, i, &cr);
        if (err != IKB_OK) {
            fprintf(stderr, "error: chapter %u mirror/header check failed: %s\n", i, ikb_err_str(err));
            ikb_stdio_close(&st);
            return 1;
        }

        char out_path[1024];
        (void)snprintf(out_path, sizeof(out_path), "%s/%u.ikc", out_dir, ce.chapter_uid);

        ikb_atomic_file_t af;
        ikb_io_t dst_io;
        err = ikb_atomic_begin(&af, out_path, &dst_io);
        if (err != IKB_OK) {
            fprintf(stderr, "error: cannot create '%s': %s\n", out_path, ikb_err_str(err));
            ikb_stdio_close(&st);
            return 1;
        }

        uint32_t copied = 0u;
        while (copied < ce.size) {
            uint32_t rem = ce.size - copied;
            size_t take = (rem > sizeof(copy_buf)) ? sizeof(copy_buf) : (size_t)rem;
            err = io.read_at(io.ctx, ce.offset + (uint64_t)copied, copy_buf, take);
            if (err == IKB_OK) {
                err = dst_io.write_at(dst_io.ctx, (uint64_t)copied, copy_buf, take);
            }
            if (err != IKB_OK) {
                ikb_atomic_abort(&af);
                ikb_stdio_close(&st);
                fprintf(stderr, "error: copy failed for '%s': %s\n", out_path, ikb_err_str(err));
                return 1;
            }
            copied += (uint32_t)take;
        }

        err = ikb_atomic_commit(&af);
        if (err != IKB_OK) {
            ikb_stdio_close(&st);
            fprintf(stderr, "error: atomic commit failed for '%s': %s\n", out_path, ikb_err_str(err));
            return 1;
        }
        split_count++;
    }

    ikb_stdio_close(&st);
    printf("Split %u chapters into %s\n", split_count, out_dir);
    return 0;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "Usage:\n"
        "  %s --pack --out <book.ikb> [metadata/cover/toc options]\n"
        "            (--chapter <ch.ikc> | --missing <uid>[:<size>])... [--verify-all]\n"
        "  %s --split <book.ikb> --out-dir <dir>\n",
        prog, prog);
}

int main(int argc, char **argv) {
    bool mode_pack  = false;
    bool mode_split = false;
    bool verify_all = false;
    bool has_ts_arg = false;
    uint64_t ts_arg = 0ull;
    uint16_t book_flags = 0u;

    const char *out_path   = NULL;
    const char *split_book = NULL;
    const char *out_dir    = NULL;
    const char *cover_path = NULL;

    uint8_t *meta_buf = (uint8_t *)malloc(65536u);
    size_t meta_cap   = 65536u;
    size_t meta_len   = 0u;

    pack_chapter_item_t *chapters = (pack_chapter_item_t *)calloc((size_t)argc + 1u, sizeof(pack_chapter_item_t));
    uint32_t ch_count = 0u;

    ikb_toc_input_t *tocs = (ikb_toc_input_t *)calloc((size_t)argc + 1u, sizeof(ikb_toc_input_t));
    uint32_t toc_count = 0u;

    if (meta_buf == NULL || chapters == NULL || tocs == NULL) {
        free(meta_buf);
        free(chapters);
        free(tocs);
        return 1;
    }

    int rc = 2;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--pack") == 0) {
            mode_pack = true;
        } else if (strcmp(a, "--split") == 0) {
            mode_split = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                split_book = argv[++i];
            }
        } else if (strcmp(a, "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(a, "--out-dir") == 0 && i + 1 < argc) {
            out_dir = argv[++i];
        } else if (strcmp(a, "--cover") == 0 && i + 1 < argc) {
            cover_path = argv[++i];
        } else if (strcmp(a, "--verify-all") == 0) {
            verify_all = true;
        } else if (strcmp(a, "--page-images") == 0) {
            book_flags |= IKB_FLAG_PAGE_IMAGES;
        } else if (strcmp(a, "--vertical-rtl") == 0) {
            book_flags |= IKB_FLAG_VERTICAL_RTL;
        } else if (strcmp(a, "--timestamp") == 0 && i + 1 < argc) {
            if (!parse_u64_str(argv[++i], &ts_arg)) {
                fprintf(stderr, "error: invalid --timestamp\n");
                goto cleanup;
            }
            has_ts_arg = true;
        } else if ((strcmp(a, "--title") == 0 || strcmp(a, "--author") == 0
                 || strcmp(a, "--lang") == 0 || strcmp(a, "--book-id") == 0
                 || strcmp(a, "--publisher") == 0 || strcmp(a, "--isbn") == 0
                 || strcmp(a, "--series") == 0 || strcmp(a, "--description") == 0
                 || strcmp(a, "--source-ver") == 0 || strcmp(a, "--generator") == 0) && i + 1 < argc) {
            const char *val = argv[++i];
            uint16_t tag = IKB_META_TITLE;
            if (strcmp(a, "--author") == 0)           tag = IKB_META_AUTHOR;
            else if (strcmp(a, "--lang") == 0)        tag = IKB_META_LANG;
            else if (strcmp(a, "--book-id") == 0)     tag = IKB_META_BOOK_ID;
            else if (strcmp(a, "--publisher") == 0)   tag = IKB_META_PUBLISHER;
            else if (strcmp(a, "--isbn") == 0)        tag = IKB_META_ISBN;
            else if (strcmp(a, "--series") == 0)      tag = IKB_META_SERIES;
            else if (strcmp(a, "--description") == 0) tag = IKB_META_DESCRIPTION;
            else if (strcmp(a, "--source-ver") == 0)  tag = IKB_META_SOURCE_VER;
            else if (strcmp(a, "--generator") == 0)   tag = IKB_META_GENERATOR;

            if (ikb_meta_append_str(meta_buf, meta_cap, &meta_len, tag, val, strlen(val)) != IKB_OK) {
                fprintf(stderr, "error: invalid metadata value for %s\n", a);
                goto cleanup;
            }
        } else if (strcmp(a, "--chapter") == 0 && i + 1 < argc) {
            chapters[ch_count].is_missing = false;
            chapters[ch_count].ikc_path   = argv[++i];
            ch_count++;
        } else if (strcmp(a, "--missing") == 0 && i + 1 < argc) {
            uint32_t muid = 0u, msz = 0u;
            if (!parse_missing_spec(argv[++i], &muid, &msz)) {
                fprintf(stderr, "error: invalid --missing spec (expected <uid>[:<size>])\n");
                goto cleanup;
            }
            chapters[ch_count].is_missing   = true;
            chapters[ch_count].missing_uid  = muid;
            chapters[ch_count].missing_size = msz;
            ch_count++;
        } else if (strcmp(a, "--chapter-title") == 0 && i + 1 < argc) {
            if (ch_count == 0u) {
                fprintf(stderr, "error: --chapter-title must follow --chapter or --missing\n");
                goto cleanup;
            }
            const char *t = argv[++i];
            size_t tlen = strlen(t);
            if (tlen > 65535u) {
                fprintf(stderr, "error: chapter title too long\n");
                goto cleanup;
            }
            tocs[toc_count].chapter_index = ch_count - 1u;
            tocs[toc_count].text_offset   = 0u;
            tocs[toc_count].title         = t;
            tocs[toc_count].title_len     = (uint16_t)tlen;
            tocs[toc_count].level         = 0u;
            toc_count++;
        } else if (strcmp(a, "--toc") == 0 && i + 1 < argc) {
            if (!parse_toc_spec(argv[++i], &tocs[toc_count])) {
                fprintf(stderr, "error: invalid --toc spec (expected <ch_idx>:<offset>:<level>:<title>)\n");
                goto cleanup;
            }
            toc_count++;
        } else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            print_usage(argv[0]);
            rc = 0;
            goto cleanup;
        } else if (mode_split && split_book == NULL && a[0] != '-') {
            split_book = a;
        } else {
            fprintf(stderr, "error: unknown or incomplete option '%s'\n", a);
            print_usage(argv[0]);
            goto cleanup;
        }
    }

    if (mode_pack == mode_split) {
        fprintf(stderr, "error: specify exactly one of --pack or --split\n");
        print_usage(argv[0]);
        goto cleanup;
    }

    if (mode_split) {
        rc = run_split_mode(split_book, out_dir);
        goto cleanup;
    }

    /* --pack mode */
    if (out_path == NULL || ch_count == 0u) {
        fprintf(stderr, "error: --pack requires --out <book.ikb> and at least one --chapter or --missing\n");
        goto cleanup;
    }

    /* design.md §5.3: SOURCE_DATE_EPOCH takes precedence over --timestamp; default omits CREATED_AT */
    const char *sde = getenv("SOURCE_DATE_EPOCH");
    uint64_t final_ts = 0ull;
    bool emit_ts = false;
    if (sde != NULL && sde[0] != '\0') {
        if (!parse_u64_str(sde, &final_ts)) {
            fprintf(stderr, "error: invalid SOURCE_DATE_EPOCH='%s'\n", sde);
            rc = 1;
            goto cleanup;
        }
        emit_ts = true;
    } else if (has_ts_arg) {
        final_ts = ts_arg;
        emit_ts = true;
    }
    if (emit_ts) {
        if (ikb_meta_append_u64(meta_buf, meta_cap, &meta_len, IKB_META_CREATED_AT, final_ts) != IKB_OK) {
            rc = 1;
            goto cleanup;
        }
    }

    ikb_cover_input_t cover_in;
    uint8_t *cover_owned = NULL;
    const ikb_cover_input_t *cover_ptr = NULL;
    if (cover_path != NULL) {
        if (load_cover_file(cover_path, &cover_in, &cover_owned) != 0) {
            fprintf(stderr, "error: unsupported or invalid cover file '%s' (expected .pgm P5, .jpg, or .png)\n", cover_path);
            rc = 1;
            goto cleanup;
        }
        cover_ptr = &cover_in;
    }

    ikb_atomic_file_t af;
    ikb_io_t dst_io;
    ikb_err_t err = ikb_atomic_begin(&af, out_path, &dst_io);
    if (err != IKB_OK) {
        fprintf(stderr, "error: cannot open '%s.tmp' for writing: %s\n", out_path, ikb_err_str(err));
        free(cover_owned);
        rc = 1;
        goto cleanup;
    }

    ikb_book_meta_buf_t mbuf;
    mbuf.data       = (meta_len > 0u) ? meta_buf : NULL;
    mbuf.size       = (uint32_t)meta_len;
    mbuf.book_flags = book_flags;

    ikb_merger_t merger;
    err = ikb_merge_begin(
        &merger, &dst_io, &mbuf, cover_ptr,
        (toc_count > 0u) ? tocs : NULL, toc_count,
        ch_count, ikb_stdio_alloc_ptr()
    );
    free(cover_owned);

    if (err != IKB_OK) {
        fprintf(stderr, "error: ikb_merge_begin failed: %s\n", ikb_err_str(err));
        ikb_atomic_abort(&af);
        rc = 1;
        goto cleanup;
    }

    for (uint32_t c = 0u; c < ch_count; c++) {
        if (chapters[c].is_missing) {
            err = ikb_merge_add_missing(&merger, chapters[c].missing_uid, chapters[c].missing_size);
            if (err != IKB_OK) {
                fprintf(stderr, "error: ikb_merge_add_missing(uid=%u) failed: %s\n",
                        chapters[c].missing_uid, ikb_err_str(err));
                ikb_merge_abort(&merger);
                ikb_atomic_abort(&af);
                rc = 1;
                goto cleanup;
            }
        } else {
            ikb_stdio_file_t ch_st;
            ikb_io_t ch_io;
            err = ikb_stdio_open_read(&ch_st, chapters[c].ikc_path, &ch_io);
            if (err != IKB_OK) {
                fprintf(stderr, "error: cannot open chapter '%s': %s\n",
                        chapters[c].ikc_path, ikb_err_str(err));
                ikb_merge_abort(&merger);
                ikb_atomic_abort(&af);
                rc = 1;
                goto cleanup;
            }
            err = ikb_merge_add_ikc(&merger, &ch_io, verify_all);
            ikb_stdio_close(&ch_st);
            if (err != IKB_OK) {
                fprintf(stderr, "error: ikb_merge_add_ikc('%s') failed: %s\n",
                        chapters[c].ikc_path, ikb_err_str(err));
                ikb_merge_abort(&merger);
                ikb_atomic_abort(&af);
                rc = 1;
                goto cleanup;
            }
        }
    }

    err = ikb_merge_finish(&merger);
    if (err != IKB_OK) {
        fprintf(stderr, "error: ikb_merge_finish failed: %s\n", ikb_err_str(err));
        ikb_atomic_abort(&af);
        rc = 1;
        goto cleanup;
    }

    err = ikb_atomic_commit(&af);
    if (err != IKB_OK) {
        fprintf(stderr, "error: atomic publish failed for '%s': %s\n", out_path, ikb_err_str(err));
        rc = 1;
        goto cleanup;
    }

    printf("Packed %u chapters into %s\n", ch_count, out_path);
    rc = 0;

cleanup:
    free(meta_buf);
    free(chapters);
    free(tocs);
    return rc;
}
