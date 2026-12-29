#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ikb/ikb_chapter.h"
#include "ikb/ikb_codec.h"
#include "ikb_stdio.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
size_t ikb_fuzz_build_seeds(const char *testdata_dir, uint8_t **out_seeds, size_t *out_lens, size_t max_seeds);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (data == NULL) {
        return 0;
    }

    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_mem_io_t mio;
    ikb_io_t io;
    ikb_mem_io_init_ro(&mio, data, size, &io);

    /*Tight fuzz memory limits to block legitimate multi-megabyte allocations on mutated headers */
    ikb_limits_t lim;
    ikb_limits_default(&lim);
    lim.max_text_bytes      = 256u * 1024u;
    lim.max_spans           = 4096u;
    lim.max_image_raw_bytes = 256u * 1024u;

    ikc_reader_t cr;
    if (ikc_open(&cr, &io, &lim) != IKB_OK) {
        return 0;
    }

    void *owner = NULL;
    ikc_chapter_view_t view;
    if (ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) != IKB_OK) {
        return 0;
    }

    for (uint32_t i = 0u; i < view.span_count && i < 64u; i++) {
        ikb_span_t sp;
        (void)ikc_view_span(&view, i, &sp);
    }
    for (uint16_t i = 0u; i < view.footnote_count && i < 64u; i++) {
        ikb_footnote_t fn;
        const char *txt = NULL;
        (void)ikc_view_footnote(&view, i, &fn, &txt);
    }
    for (uint16_t i = 0u; i < view.image_count && i < 16u; i++) {
        ikb_image_info_t img;
        const char *alt = NULL;
        if (ikc_view_image(&view, i, &img, &alt) == IKB_OK && img.pixel_fmt != IKB_PIX_NONE) {
            if (img.data_size <= 65536u) {
                void *blob = malloc(img.data_size > 0u ? img.data_size : 1u);
                if (blob != NULL) {
                    (void)ikc_read_image_blob(&cr, &img, blob, img.data_size);
                    free(blob);
                }
            }
            if (ikb_pixel_fmt_is_native((ikb_pixel_fmt_t)img.pixel_fmt)) {
                size_t l8_cap = (size_t)img.enc_w * (size_t)img.enc_h;
                if (l8_cap > 0u && l8_cap <= 65536u) {
                    void *pix = malloc(l8_cap);
                    if (pix != NULL) {
                        (void)ikc_decode_image(&cr, &img, alloc, IKB_PIX_L8, IKB_DITHER_NONE, pix, l8_cap);
                        free(pix);
                    }
                }
            }
        }
    }

    uint32_t ext_u16 = 0u;
    if (ikc_utf8_to_ext_utf16(&view, view.text_size, &ext_u16) == IKB_OK) {
        uint32_t u8_back = 0u;
        (void)ikc_ext_utf16_to_utf8(&view, ext_u16 / 2u, &u8_back);
    }

    alloc->free(alloc->ctx, owner);
    return 0;
}

static uint8_t *load_seed_file(const char *dir, const char *name, size_t *out_len) {
    char path[1024];
    (void)snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz <= 0 || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (buf == NULL) { fclose(fp); return NULL; }
    if (fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_len = (size_t)sz;
    return buf;
}

size_t ikb_fuzz_build_seeds(const char *testdata_dir, uint8_t **out_seeds, size_t *out_lens, size_t max_seeds) {
    const char *files[] = { "minimal.ikc", "rich_illustrated.ikc", "verbatim_missing_img.ikc" };
    size_t count = 0u;
    for (size_t i = 0u; i < 3u && count < max_seeds; i++) {
        size_t len = 0u;
        uint8_t *b = load_seed_file(testdata_dir, files[i], &len);
        if (b != NULL) {
            out_seeds[count] = b;
            out_lens[count]  = len;
            count++;
        }
    }
    return count;
}
