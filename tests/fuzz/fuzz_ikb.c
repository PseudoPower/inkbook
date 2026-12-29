#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ikb/ikb_book.h"
#include "ikb/ikb_chapter.h"
#include "ikb/ikb_codec.h"
#include "ikb_stdio.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
size_t ikb_fuzz_build_seeds(const char *testdata_dir, uint8_t **out_seeds, size_t *out_lens, size_t max_seeds);

static bool noop_meta_cb(uint16_t tag, const uint8_t *val, uint16_t slice_len,
                         uint16_t total_len, bool truncated, void *ctx) {
    (void)tag; (void)val; (void)slice_len; (void)total_len; (void)truncated; (void)ctx;
    return true;
}

static bool noop_toc_cb(uint32_t toc_index, const ikb_toc_entry_t *entry,
                        const char *title, uint16_t slice_len, bool truncated, void *ctx) {
    (void)toc_index; (void)entry; (void)title; (void)slice_len; (void)truncated; (void)ctx;
    return true;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (data == NULL) {
        return 0;
    }

    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_mem_io_t mio;
    ikb_io_t io;
    ikb_mem_io_init_ro(&mio, data, size, &io);

    ikb_limits_t lim;
    ikb_limits_default(&lim);
    lim.max_text_bytes      = 128u * 1024u;
    lim.max_spans           = 2048u;
    lim.max_image_raw_bytes = 128u * 1024u;
    lim.max_meta_bytes      = 64u * 1024u;
    lim.max_toc_bytes       = 64u * 1024u;
    lim.max_chapters        = 256u;

    ikb_reader_t br;
    if (ikb_open(&br, &io, &lim) != IKB_OK) {
        return 0;
    }

    /* Exercise both buffered and zero-heap 2-pass streaming paths! */
    (void)ikb_read_meta(&br, alloc, noop_meta_cb, NULL);
    (void)ikb_read_meta(&br, NULL,  noop_meta_cb, NULL);

    (void)ikb_read_toc(&br, alloc, noop_toc_cb, NULL);
    (void)ikb_read_toc(&br, NULL,  noop_toc_cb, NULL);

    ikb_cover_hdr_t chdr;
    if (ikb_read_cover(&br, &chdr, NULL, 0u) == IKB_OK) {
        if (ikb_pixel_fmt_is_native((ikb_pixel_fmt_t)chdr.pixel_fmt)) {
            size_t cap = (size_t)chdr.enc_w * (size_t)chdr.enc_h;
            if (cap > 0u && cap <= 65536u) {
                void *pix = malloc(cap);
                if (pix != NULL) {
                    (void)ikb_decode_cover(&br, alloc, IKB_PIX_L8, IKB_DITHER_NONE, NULL, pix, cap);
                    free(pix);
                }
            }
        }
    }

    (void)ikb_verify_index(&br);
    (void)ikb_verify_index_uids(&br, alloc);
    (void)ikb_find_chapter_by_uid(&br, 102u, NULL, NULL);

    uint32_t max_ch = (br.hdr.chapter_count < 8u) ? br.hdr.chapter_count : 8u;
    for (uint32_t i = 0u; i < max_ch; i++) {
        ikc_reader_t cr;
        if (ikb_open_chapter(&br, i, &cr) == IKB_OK) {
            void *owner = NULL;
            ikc_chapter_view_t view;
            if (ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_OK) {
                alloc->free(alloc->ctx, owner);
            }
        }
    }

    return 0;
}

size_t ikb_fuzz_build_seeds(const char *testdata_dir, uint8_t **out_seeds, size_t *out_lens, size_t max_seeds) {
    if (max_seeds == 0u) return 0u;
    char path[1024];
    (void)snprintf(path, sizeof(path), "%s/sample_book.ikb", testdata_dir);
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) return 0u;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return 0u; }
    long sz = ftell(fp);
    if (sz <= 0 || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return 0u; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (buf == NULL) { fclose(fp); return 0u; }
    if (fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return 0u;
    }
    fclose(fp);
    out_seeds[0] = buf;
    out_lens[0]  = (size_t)sz;
    return 1u;
}
