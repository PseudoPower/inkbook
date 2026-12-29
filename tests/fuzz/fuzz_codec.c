#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ikb/ikb_codec.h"
#include "ikb_stdio.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
size_t ikb_fuzz_build_seeds(const char *testdata_dir, uint8_t **out_seeds, size_t *out_lens, size_t max_seeds);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (data == NULL || size == 0u) {
        return 0;
    }

    /* 1. Exercise CRC-32 & combine */
    uint32_t c_all = ikb_crc32(data, size);
    size_t mid = size / 2u;
    uint32_t c1 = ikb_crc32(data, mid);
    uint32_t c2 = ikb_crc32(data + mid, size - mid);
    if (ikb_crc32_combine(c1, c2, (uint64_t)(size - mid)) != c_all) {
        abort();
    }

    /* 2. Exercise PackBits decoder & IO streaming decoder */
    uint8_t dst_buf[1024];
    uint32_t stride = (uint32_t)(data[0] % 64u) + 1u;
    uint32_t rows   = (uint32_t)((size > 1u ? data[1] : 1u) % 16u) + 1u;
    if ((size_t)stride * (size_t)rows <= sizeof(dst_buf)) {
        (void)ikb_packbits_decode(data, size, dst_buf, stride, rows);

        ikb_mem_io_t mio;
        ikb_io_t io;
        ikb_mem_io_init_ro(&mio, data, size, &io);
        ikb_packbits_stream_t pst;
        ikb_packbits_stream_init(&pst, &io, 0ull, (uint32_t)size);
        bool ok = true;
        for (uint32_t r = 0u; r < rows; r++) {
            if (ikb_packbits_stream_decode_row(&pst, dst_buf + (size_t)r * stride, stride) != IKB_OK) {
                ok = false;
                break;
            }
        }
        if (ok) {
            (void)ikb_packbits_stream_finish(&pst);
        }
    }

    /* 3. Exercise LZ4 Raw Block decoder with varied claimed raw_size */
    size_t raw_claim = ((size_t)data[0] * 4u) % sizeof(dst_buf);
    (void)ikb_lz4_decode(data, size, dst_buf, raw_claim);

    /* 4. Exercise LZ4 encoder + PackBits encoder roundtrip on arbitrary input <= 2048 B */
    if (size <= 2048u) {
        uint8_t comp[2100];
        uint8_t round[2048];
        uint32_t lz4_scratch[IKB_LZ4_HASH_ENTRIES];
        size_t comp_len = 0u;
        ikb_err_t err = ikb_lz4_encode_with_scratch(data, size, comp, sizeof(comp), lz4_scratch, &comp_len);
        if (err == IKB_OK) {
            if (comp_len >= size || ikb_lz4_decode(comp, comp_len, round, size) != IKB_OK
                || memcmp(round, data, size) != 0) {
                abort();
            }
        }

        size_t pb_len = 0u;
        if (ikb_packbits_encode(data, (uint32_t)size, 1u, comp, sizeof(comp), &pb_len) == IKB_OK) {
            if (ikb_packbits_decode(comp, pb_len, round, (uint32_t)size, 1u) != IKB_OK
                || memcmp(round, data, size) != 0) {
                abort();
            }
        }
    }

    /* 5. Exercise pixel conversions across native formats */
    if (size >= 36u) {
        uint16_t w = (uint16_t)((data[0] % 31u) + 1u);
        uint16_t h = (uint16_t)((data[1] % 7u) + 1u);
        ikb_pixel_fmt_t sfmt = (ikb_pixel_fmt_t)((data[2] % 4u) + 1u);
        ikb_pixel_fmt_t dfmt = (ikb_pixel_fmt_t)((data[3] % 4u) + 1u);
        ikb_dither_t dith    = (ikb_dither_t)(data[4] % 3u);
        uint16_t ss = 0u, ds = 0u;
        (void)ikb_pixel_calc_stride(sfmt, w, &ss);
        (void)ikb_pixel_calc_stride(dfmt, w, &ds);
        if ((size_t)ss * h <= size - 5u && (size_t)ds * h <= sizeof(dst_buf)) {
            (void)ikb_pixel_convert(data + 5u, ss, sfmt, dst_buf, ds, dfmt, w, h, dith, ikb_stdio_alloc_ptr());
        }
    }

    return 0;
}

size_t ikb_fuzz_build_seeds(const char *testdata_dir, uint8_t **out_seeds, size_t *out_lens, size_t max_seeds) {
    (void)testdata_dir;
    if (max_seeds < 3u) return 0u;

    /* Seed 0: Valid LZ4 compressed buffer */
    const char *sample = "InkBook LZ4 Raw Block fuzz seed! InkBook LZ4 Raw Block fuzz seed! 墨水屏阅读器测试。";
    size_t slen = strlen(sample);
    uint8_t *s0 = (uint8_t *)malloc(slen);
    size_t c0_len = 0u;
    if (s0 != NULL && ikb_lz4_encode((const uint8_t *)sample, slen, s0, slen, ikb_stdio_alloc_ptr(), &c0_len) == IKB_OK) {
        out_seeds[0] = s0;
        out_lens[0]  = c0_len;
    } else {
        free(s0);
        return 0u;
    }

    /* Seed 1: Valid PackBits compressed buffer */
    uint8_t raw1[64];
    for (size_t i = 0u; i < 64u; i++) raw1[i] = (uint8_t)((i / 8u) * 0x22u);
    uint8_t *s1 = (uint8_t *)malloc(128u);
    size_t pb_len = 0u;
    if (s1 != NULL && ikb_packbits_encode(raw1, 16u, 4u, s1, 128u, &pb_len) == IKB_OK) {
        out_seeds[1] = s1;
        out_lens[1]  = pb_len;
    } else {
        free(s1);
        return 1u;
    }

    /* Seed 2: Raw pixel & pattern data */
    uint8_t *s2 = (uint8_t *)malloc(128u);
    if (s2 == NULL) return 2u;
    for (size_t i = 0u; i < 128u; i++) s2[i] = (uint8_t)(i * 13u);
    out_seeds[2] = s2;
    out_lens[2]  = 128u;
    return 3u;
}
