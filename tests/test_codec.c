#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ikb/ikb_codec.h"
#include "ikb_stdio.h"

#ifdef IKB_HAVE_SYSTEM_LZ4
#include <lz4.h>
#endif

static int g_tests_run    = 0;
static int g_tests_failed = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

#define RUN_TEST(fn) do { \
    int before = g_tests_failed; \
    g_tests_run++; \
    fn(); \
    if (g_tests_failed == before) { \
        printf("  [PASS] %s\n", #fn); \
    } else { \
        printf("  [FAIL] %s\n", #fn); \
    } \
} while (0)

static uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

/* -------------------------------------------------------------------------
 * 1. CRC-32 & ikb_crc32_combine tests
 * ------------------------------------------------------------------------- */
static void test_crc32_vectors_and_combine(void) {
    /* Standard IEEE 802.3 test vectors */
    CHECK(ikb_crc32(NULL, 0u) == 0x00000000u);
    CHECK(ikb_crc32("", 0u) == 0x00000000u);
    CHECK(ikb_crc32("123456789", 9u) == 0xCBF43926u);
    CHECK(ikb_crc32("a", 1u) == 0xE8B7BE43u);
    CHECK(ikb_crc32("abc", 3u) == 0x352441C2u);
    CHECK(ikb_crc32("The quick brown fox jumps over the lazy dog", 43u) == 0x414FA339u);

    uint8_t zeros[32];
    uint8_t ones[32];
    uint8_t inc[32];
    memset(zeros, 0x00, sizeof(zeros));
    memset(ones, 0xFF, sizeof(ones));
    for (size_t i = 0u; i < 32u; i++) {
        inc[i] = (uint8_t)i;
    }
    CHECK(ikb_crc32(zeros, 32u) == 0x190A55ADu);
    CHECK(ikb_crc32(ones, 32u) == 0xFF6CAB0Bu);
    CHECK(ikb_crc32(inc, 32u) == 0x91267E8Au);

    /* Incremental update + GF(2) combine across varied buffer sizes & splits */
    const size_t total = 70000u;
    uint8_t *buf = (uint8_t *)malloc(total);
    CHECK(buf != NULL);
    uint32_t rng = 0x12345678u;
    for (size_t i = 0u; i < total; i++) {
        buf[i] = (uint8_t)(xorshift32(&rng) & 0xFFu);
    }

    uint32_t full_crc = ikb_crc32(buf, total);

    const size_t splits[] = { 0u, 1u, 2u, 3u, 7u, 15u, 16u, 63u, 64u, 255u, 256u, 4096u, 33333u, 65536u, 69999u, 70000u };
    for (size_t s = 0u; s < sizeof(splits) / sizeof(splits[0]); s++) {
        size_t cut = splits[s];
        uint32_t c1 = ikb_crc32(buf, cut);
        uint32_t c2 = ikb_crc32(buf + cut, total - cut);

        uint32_t chained  = ikb_crc32_update(c1, buf + cut, total - cut);
        uint32_t combined = ikb_crc32_combine(c1, c2, (uint64_t)(total - cut));
        CHECK(chained == full_crc);
        CHECK(combined == full_crc);
    }

    free(buf);
}

/* -------------------------------------------------------------------------
 * 2. PackBits RLE tests (row-independence, streaming, malformed inputs)
 * ------------------------------------------------------------------------- */
static void test_packbits_row_independence_and_malformed(void) {
    /* Multi-row image where row 0 ends with 0xAA and row 1 begins with 0xAA:
     * encoder MUST NOT merge runs across row boundaries! */
    const uint32_t stride = 19u;
    const uint32_t rows   = 5u;
    uint8_t raw[19 * 5];
    for (uint32_t r = 0u; r < rows; r++) {
        uint8_t *row = raw + r * stride;
        for (uint32_t x = 0u; x < stride; x++) {
            row[x] = (uint8_t)((r * 37u + x * 13u) & 0xFFu);
        }
        /* Force identical bytes across boundary and internal repeats */
        row[0]  = 0xAAu;
        row[1]  = 0xAAu;
        row[2]  = 0xAAu;
        row[16] = 0xAAu;
        row[17] = 0xAAu;
        row[18] = 0xAAu;
    }

    size_t bound = ikb_packbits_compress_bound(stride, rows);
    CHECK(bound > 0u);
    uint8_t *enc = (uint8_t *)malloc(bound);
    CHECK(enc != NULL);

    size_t enc_len = 0u;
    CHECK(ikb_packbits_encode(raw, stride, rows, enc, bound, &enc_len) == IKB_OK);
    CHECK(enc_len > 0u && enc_len <= bound);

    /* Full decode roundtrip */
    uint8_t dec[19 * 5];
    memset(dec, 0, sizeof(dec));
    CHECK(ikb_packbits_decode(enc, enc_len, dec, stride, rows) == IKB_OK);
    CHECK(memcmp(raw, dec, sizeof(raw)) == 0);

    /* Per-row independent decode via ikb_packbits_decode_row */
    size_t pos = 0u;
    for (uint32_t r = 0u; r < rows; r++) {
        uint8_t row_out[19];
        CHECK(ikb_packbits_decode_row(enc, enc_len, &pos, row_out, stride) == IKB_OK);
        CHECK(memcmp(row_out, raw + r * stride, stride) == 0);
    }
    CHECK(pos == enc_len);

    /* IO streaming per-row decode via ikb_packbits_stream_t */
    ikb_mem_io_t mio;
    ikb_io_t io;
    ikb_mem_io_init_ro(&mio, enc, enc_len, &io);
    ikb_packbits_stream_t pst;
    ikb_packbits_stream_init(&pst, &io, 0ull, (uint32_t)enc_len);
    for (uint32_t r = 0u; r < rows; r++) {
        uint8_t row_out[19];
        CHECK(ikb_packbits_stream_decode_row(&pst, row_out, stride) == IKB_OK);
        CHECK(memcmp(row_out, raw + r * stride, stride) == 0);
    }
    CHECK(ikb_packbits_stream_finish(&pst) == IKB_OK);

    /* Malformed 1: Repeat run crossing row boundary (2 rows of 4 B encoded as single 8-byte repeat) */
    const uint8_t cross_repeat[2] = { (uint8_t)(257u - 8u), 0x55u };
    uint8_t small_out[8];
    CHECK(ikb_packbits_decode(cross_repeat, sizeof(cross_repeat), small_out, 4u, 2u) == IKB_ERR_FORMAT);

    /* Malformed 2: Literal run crossing row boundary */
    const uint8_t cross_lit[9] = { 7u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };
    CHECK(ikb_packbits_decode(cross_lit, sizeof(cross_lit), small_out, 4u, 2u) == IKB_ERR_FORMAT);

    /* Valid 0x80 NO-OP bytes before, between, and after runs */
    const uint8_t with_noops[6] = { 0x80u, (uint8_t)(257u - 4u), 0x77u, 0x80u, 0x80u, 0x80u };
    CHECK(ikb_packbits_decode(with_noops, sizeof(with_noops), small_out, 4u, 1u) == IKB_OK);
    CHECK(small_out[0] == 0x77u && small_out[3] == 0x77u);

    /* Malformed 3: Truncated literal run & truncated repeat value & trailing non-NO-OP */
    const uint8_t trunc_lit[3] = { 3u, 0xAAu, 0xBBu };
    CHECK(ikb_packbits_decode(trunc_lit, sizeof(trunc_lit), small_out, 4u, 1u) == IKB_ERR_FORMAT);
    const uint8_t trunc_rep[1] = { 0xFFu };
    CHECK(ikb_packbits_decode(trunc_rep, sizeof(trunc_rep), small_out, 2u, 1u) == IKB_ERR_FORMAT);
    const uint8_t trailing_extra[4] = { (uint8_t)(257u - 4u), 0x11u, 0x00u, 0x22u };
    CHECK(ikb_packbits_decode(trailing_extra, sizeof(trailing_extra), small_out, 4u, 1u) == IKB_ERR_FORMAT);

    free(enc);
}

/* -------------------------------------------------------------------------
 * 3. LZ4 Raw Block edge cases, attacks, and official liblz4 interop
 * ------------------------------------------------------------------------- */
static void verify_lz4_roundtrip_and_system(const uint8_t *raw, size_t raw_size) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    uint8_t *comp = (uint8_t *)malloc(raw_size > 0u ? raw_size : 1u);
    uint8_t *dec  = (uint8_t *)malloc(raw_size > 0u ? raw_size : 1u);
    CHECK(comp != NULL && dec != NULL);

    size_t comp_len = 0u;
    ikb_err_t err = ikb_lz4_encode(raw, raw_size, comp, raw_size, alloc, &comp_len);
    if (raw_size < 13u) {
        CHECK(err == IKB_ERR_ABORTED);
        free(comp);
        free(dec);
        return;
    }

    if (err == IKB_OK) {
        CHECK(comp_len > 0u && comp_len < raw_size);
        memset(dec, 0xCC, raw_size);
        CHECK(ikb_lz4_decode(comp, comp_len, dec, raw_size) == IKB_OK);
        CHECK(memcmp(raw, dec, raw_size) == 0);

#ifdef IKB_HAVE_SYSTEM_LZ4
        uint8_t *sys_dec = (uint8_t *)malloc(raw_size);
        CHECK(sys_dec != NULL);
        memset(sys_dec, 0x33, raw_size);
        int sys_ret = LZ4_decompress_safe((const char *)comp, (char *)sys_dec, (int)comp_len, (int)raw_size);
        if (sys_ret != (int)raw_size || memcmp(raw, sys_dec, raw_size) != 0) {
            fprintf(stderr, "System LZ4_decompress_safe mismatch on raw_size=%zu comp_len=%zu (ret=%d)\n",
                    raw_size, comp_len, sys_ret);
            free(sys_dec);
            free(comp);
            free(dec);
            CHECK(false);
        }
        free(sys_dec);
#endif
    } else {
        CHECK(err == IKB_ERR_ABORTED);
    }

    free(comp);
    free(dec);
}

static void test_lz4_edge_cases_and_attacks(void) {
    /* Boundary sizes 0..12 MUST return IKB_ERR_ABORTED */
    uint8_t small[32];
    memset(small, 'A', sizeof(small));
    for (size_t sz = 0u; sz <= 12u; sz++) {
        verify_lz4_roundtrip_and_system(small, sz);
    }

    /* Exact 13-byte RLE compressible block ('A' * 13 -> 10 B compressed, last 5 B literals, match at pos 1 == 12 B from end!) */
    {
        uint8_t comp[16];
        uint8_t dec[13];
        size_t comp_len = 0u;
        CHECK(ikb_lz4_encode(small, 13u, comp, sizeof(comp), ikb_stdio_alloc_ptr(), &comp_len) == IKB_OK);
        CHECK(comp_len == 10u);
        CHECK(ikb_lz4_decode(comp, comp_len, dec, 13u) == IKB_OK);
        CHECK(memcmp(dec, small, 13u) == 0);
        verify_lz4_roundtrip_and_system(small, 13u);
    }

    /* Exact 13..32 byte varied compressible & incompressible blocks */
    for (size_t sz = 13u; sz <= 32u; sz++) {
        verify_lz4_roundtrip_and_system(small, sz);
        uint8_t seq[32];
        for (size_t i = 0u; i < sz; i++) {
            seq[i] = (uint8_t)(i * 17u + 3u);
        }
        verify_lz4_roundtrip_and_system(seq, sz);
    }

    /* Overlapping RLE matches (periods 1, 2, 3, 4, 7) and multi-64KB sliding window blocks */
    const size_t big_sz = 180000u; /* > 2.7 x 64 KiB */
    uint8_t *big = (uint8_t *)malloc(big_sz);
    CHECK(big != NULL);

    /* Pattern A: pure RLE */
    memset(big, 0x5Au, big_sz);
    verify_lz4_roundtrip_and_system(big, big_sz);

    /* Pattern B: 3-byte overlapping periodic pattern */
    for (size_t i = 0u; i < big_sz; i++) {
        big[i] = (uint8_t)("INK"[i % 3u]);
    }
    verify_lz4_roundtrip_and_system(big, big_sz);

    /* Pattern C: realistic mixed CJK + ASCII + long literal sections + >64KB distance repeats */
    uint32_t rng = 0xCAFEBABEu;
    size_t pos = 0u;
    while (pos < big_sz) {
        uint32_t mode = xorshift32(&rng) % 4u;
        size_t chunk = (size_t)(xorshift32(&rng) % 700u) + 16u;
        if (pos + chunk > big_sz) chunk = big_sz - pos;
        if (mode == 0u) {
            /* High-entropy literal run */
            for (size_t k = 0u; k < chunk; k++) {
                big[pos + k] = (uint8_t)(xorshift32(&rng) & 0xFFu);
            }
        } else if (mode == 1u) {
            /* Repeat byte */
            memset(big + pos, (int)(xorshift32(&rng) & 0xFFu), chunk);
        } else if (mode == 2u && pos > 500u) {
            /* Near back-reference */
            size_t back = (size_t)(xorshift32(&rng) % 400u) + 1u;
            for (size_t k = 0u; k < chunk; k++) {
                big[pos + k] = big[pos + k - back];
            }
        } else {
            /* Prose-like phrase */
            const char *phrase = "墨水屏电子书排版引擎 InkBook LZ4_RAW 块压缩测试。";
            size_t plen = strlen(phrase);
            for (size_t k = 0u; k < chunk; k++) {
                big[pos + k] = (uint8_t)phrase[k % plen];
            }
        }
        pos += chunk;
    }
    verify_lz4_roundtrip_and_system(big, big_sz);
    free(big);

    /* 200 randomized sizes & patterns cross-checked against official LZ4_decompress_safe */
    for (uint32_t t = 0u; t < 200u; t++) {
        size_t sz = (size_t)(xorshift32(&rng) % 12000u) + 13u;
        uint8_t *buf = (uint8_t *)malloc(sz);
        CHECK(buf != NULL);
        uint32_t mask = (t % 3u == 0u) ? 0x03u : ((t % 3u == 1u) ? 0x0Fu : 0xFFu);
        for (size_t i = 0u; i < sz; i++) {
            buf[i] = (uint8_t)(xorshift32(&rng) & mask);
        }
        verify_lz4_roundtrip_and_system(buf, sz);
        free(buf);
    }

    /* Adversarial LZ4 decoder attack vectors */
    uint8_t dst[64];

    /* Attack 1: 32-bit / size_t literal-length extension overflow bomb (20 * 255 > 64) */
    uint8_t lit_overflow[32];
    lit_overflow[0] = 0xF0u;
    memset(lit_overflow + 1, 255, sizeof(lit_overflow) - 1u);
    CHECK(ikb_lz4_decode(lit_overflow, sizeof(lit_overflow), dst, sizeof(dst)) == IKB_ERR_FORMAT);

    /* Attack 2: Match-length extension overflow bomb */
    uint8_t match_overflow[32];
    match_overflow[0] = 0x1Fu; /* 1 literal, 15+ match */
    match_overflow[1] = 'X';
    match_overflow[2] = 1u;    /* offset = 1 */
    match_overflow[3] = 0u;
    memset(match_overflow + 4, 255, sizeof(match_overflow) - 4u);
    CHECK(ikb_lz4_decode(match_overflow, sizeof(match_overflow), dst, sizeof(dst)) == IKB_ERR_FORMAT);

    /* Attack 3: Zero offset (offset == 0) */
    const uint8_t zero_off[5] = { 0x10u, 'A', 0x00u, 0x00u, 0x00u };
    CHECK(ikb_lz4_decode(zero_off, sizeof(zero_off), dst, 5u) == IKB_ERR_FORMAT);

    /* Attack 4: Out-of-bounds offset (offset == 2 when only 1 byte produced) */
    const uint8_t oob_off[5] = { 0x10u, 'A', 0x02u, 0x00u, 0x00u };
    CHECK(ikb_lz4_decode(oob_off, sizeof(oob_off), dst, 5u) == IKB_ERR_FORMAT);

    /* Attack 5: Stream ending immediately after a match without a trailing literal sequence (§3.3 rule 1) */
    const uint8_t no_trailing_lit[4] = { 0x10u, 'A', 0x01u, 0x00u };
    CHECK(ikb_lz4_decode(no_trailing_lit, sizeof(no_trailing_lit), dst, 5u) == IKB_ERR_FORMAT);

    /* Attack 6: Truncated 1-byte offset */
    const uint8_t trunc_off[3] = { 0x10u, 'A', 0x01u };
    CHECK(ikb_lz4_decode(trunc_off, sizeof(trunc_off), dst, 5u) == IKB_ERR_FORMAT);

    /* Attack 7: Exact decode length mismatch (underrun / overrun) */
    const uint8_t one_lit[2] = { 0x10u, 'Z' };
    CHECK(ikb_lz4_decode(one_lit, sizeof(one_lit), dst, 1u) == IKB_OK && dst[0] == 'Z');
    CHECK(ikb_lz4_decode(one_lit, sizeof(one_lit), dst, 2u) == IKB_ERR_FORMAT);
}

/* -------------------------------------------------------------------------
 * 4. Pixel formats (I1/I2/I4/L8), dithering, and integer scaling tests
 * ------------------------------------------------------------------------- */
static void test_pixel_pack_unpack_dither_and_scale(void) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();

    /* Odd & tile-crossing widths for I1, I2, I4, L8 */
    const uint16_t widths[] = { 1u, 2u, 3u, 4u, 5u, 7u, 8u, 9u, 15u, 17u, 63u, 64u, 65u, 131u };
    const uint16_t height = 7u;

    for (size_t wi = 0u; wi < sizeof(widths) / sizeof(widths[0]); wi++) {
        uint16_t w = widths[wi];

        /* I4 exact roundtrip: high nibble = even x, low nibble = odd x+1, (v << 4) | v */
        uint16_t i4_stride = 0u;
        CHECK(ikb_pixel_calc_stride(IKB_PIX_I4, w, &i4_stride) == IKB_OK);
        CHECK(i4_stride == (w + 1u) / 2u);

        uint8_t src_l8[131 * 7];
        uint8_t packed_i4[66 * 7];
        uint8_t unpacked_l8[131 * 7];

        for (uint16_t y = 0u; y < height; y++) {
            for (uint16_t x = 0u; x < w; x++) {
                uint8_t q = (uint8_t)((x + y * 3u) & 0x0Fu);
                src_l8[y * w + x] = (uint8_t)((q << 4) | q);
            }
        }
        memset(packed_i4, 0xFF, sizeof(packed_i4));
        CHECK(ikb_pixel_convert(src_l8, w, IKB_PIX_L8, packed_i4, i4_stride, IKB_PIX_I4, w, height, IKB_DITHER_NONE, NULL) == IKB_OK);

        for (uint16_t y = 0u; y < height; y++) {
            const uint8_t *row = packed_i4 + y * i4_stride;
            CHECK(ikb_pixel_row_padding_valid(IKB_PIX_I4, row, w, i4_stride));
            /* Check MSB-first packing explicitly on first pixel */
            uint8_t q0 = (uint8_t)((0u + y * 3u) & 0x0Fu);
            CHECK((row[0] >> 4) == q0);
            if (w == 1u) {
                CHECK((row[0] & 0x0Fu) == 0u);
            }
        }
        CHECK(ikb_pixel_convert(packed_i4, i4_stride, IKB_PIX_I4, unpacked_l8, w, IKB_PIX_L8, w, height, IKB_DITHER_NONE, NULL) == IKB_OK);
        CHECK(memcmp(src_l8, unpacked_l8, (size_t)w * height) == 0);

        /* Verify dirty trailing bits are detected by ikb_pixel_row_padding_valid */
        if ((w & 1u) != 0u) {
            packed_i4[i4_stride - 1u] |= 0x01u;
            CHECK(!ikb_pixel_row_padding_valid(IKB_PIX_I4, packed_i4, w, i4_stride));
        }

        /* I2 exact roundtrip (v * 85) */
        uint16_t i2_stride = 0u;
        CHECK(ikb_pixel_calc_stride(IKB_PIX_I2, w, &i2_stride) == IKB_OK);
        uint8_t packed_i2[34 * 7];
        for (uint16_t y = 0u; y < height; y++) {
            for (uint16_t x = 0u; x < w; x++) {
                uint8_t q = (uint8_t)((x + y) & 0x03u);
                src_l8[y * w + x] = (uint8_t)(q * 85u);
            }
        }
        CHECK(ikb_pixel_convert(src_l8, w, IKB_PIX_L8, packed_i2, i2_stride, IKB_PIX_I2, w, height, IKB_DITHER_NONE, NULL) == IKB_OK);
        for (uint16_t y = 0u; y < height; y++) {
            CHECK(ikb_pixel_row_padding_valid(IKB_PIX_I2, packed_i2 + y * i2_stride, w, i2_stride));
        }
        CHECK(ikb_pixel_convert(packed_i2, i2_stride, IKB_PIX_I2, unpacked_l8, w, IKB_PIX_L8, w, height, IKB_DITHER_NONE, NULL) == IKB_OK);
        CHECK(memcmp(src_l8, unpacked_l8, (size_t)w * height) == 0);

        /* I1 exact roundtrip (v ? 0xFF : 0x00) */
        uint16_t i1_stride = 0u;
        CHECK(ikb_pixel_calc_stride(IKB_PIX_I1, w, &i1_stride) == IKB_OK);
        uint8_t packed_i1[18 * 7];
        for (uint16_t y = 0u; y < height; y++) {
            for (uint16_t x = 0u; x < w; x++) {
                src_l8[y * w + x] = ((x ^ y) & 1u) ? 0xFFu : 0x00u;
            }
        }
        CHECK(ikb_pixel_convert(src_l8, w, IKB_PIX_L8, packed_i1, i1_stride, IKB_PIX_I1, w, height, IKB_DITHER_NONE, NULL) == IKB_OK);
        for (uint16_t y = 0u; y < height; y++) {
            CHECK(ikb_pixel_row_padding_valid(IKB_PIX_I1, packed_i1 + y * i1_stride, w, i1_stride));
        }
        CHECK(ikb_pixel_convert(packed_i1, i1_stride, IKB_PIX_I1, unpacked_l8, w, IKB_PIX_L8, w, height, IKB_DITHER_NONE, NULL) == IKB_OK);
        CHECK(memcmp(src_l8, unpacked_l8, (size_t)w * height) == 0);
    }

    /* Bayer4 dithering: zero noise on exact GC16 levels & monotonic density across 0..255 */
    {
        uint8_t patch_l8[16 * 16];
        uint8_t patch_i1[2 * 16];
        uint8_t out_l8[16 * 16];
        uint32_t prev_sum = 0u;

        for (uint32_t gray = 0u; gray <= 255u; gray += 5u) {
            memset(patch_l8, (int)gray, sizeof(patch_l8));
            CHECK(ikb_pixel_convert(patch_l8, 16u, IKB_PIX_L8, patch_i1, 2u, IKB_PIX_I1, 16u, 16u, IKB_DITHER_BAYER4, NULL) == IKB_OK);
            CHECK(ikb_pixel_convert(patch_i1, 2u, IKB_PIX_I1, out_l8, 16u, IKB_PIX_L8, 16u, 16u, IKB_DITHER_NONE, NULL) == IKB_OK);
            uint32_t sum = 0u;
            for (size_t k = 0u; k < sizeof(out_l8); k++) sum += out_l8[k];
            if (gray == 0u)   CHECK(sum == 0u);
            if (gray == 255u) CHECK(sum == 255u * 256u);
            CHECK(sum >= prev_sum);
            prev_sum = sum;
        }

        /* Exact GC16 level 7 * 17 = 119 -> Bayer4 to I4 MUST produce uniform 119 everywhere */
        memset(patch_l8, 119, sizeof(patch_l8));
        uint8_t patch_i4[8 * 16];
        CHECK(ikb_pixel_convert(patch_l8, 16u, IKB_PIX_L8, patch_i4, 8u, IKB_PIX_I4, 16u, 16u, IKB_DITHER_BAYER4, NULL) == IKB_OK);
        CHECK(ikb_pixel_convert(patch_i4, 8u, IKB_PIX_I4, out_l8, 16u, IKB_PIX_L8, 16u, 16u, IKB_DITHER_NONE, NULL) == IKB_OK);
        for (size_t k = 0u; k < sizeof(out_l8); k++) {
            CHECK(out_l8[k] == 119u);
        }
    }

    /* Floyd-Steinberg dithering: gradient energy preservation & scratch_alloc check */
    {
        const uint16_t gw = 65u, gh = 32u;
        uint8_t grad_l8[65 * 32];
        uint8_t fs_i4[33 * 32];
        uint8_t fs_i1[9 * 32];
        uint8_t recon_l8[65 * 32];

        uint64_t src_sum = 0ull;
        for (uint16_t y = 0u; y < gh; y++) {
            for (uint16_t x = 0u; x < gw; x++) {
                uint8_t v = (uint8_t)((x * 255u) / (gw - 1u));
                grad_l8[y * gw + x] = v;
                src_sum += v;
            }
        }

        /* NULL scratch_alloc MUST fail cleanly with IKB_ERR_INVALID_ARG for FS down-quantization */
        CHECK(ikb_pixel_convert(grad_l8, gw, IKB_PIX_L8, fs_i4, 33u, IKB_PIX_I4, gw, gh, IKB_DITHER_FS, NULL) == IKB_ERR_INVALID_ARG);

        CHECK(ikb_pixel_convert(grad_l8, gw, IKB_PIX_L8, fs_i4, 33u, IKB_PIX_I4, gw, gh, IKB_DITHER_FS, alloc) == IKB_OK);
        for (uint16_t y = 0u; y < gh; y++) {
            CHECK(ikb_pixel_row_padding_valid(IKB_PIX_I4, fs_i4 + y * 33u, gw, 33u));
        }
        CHECK(ikb_pixel_convert(fs_i4, 33u, IKB_PIX_I4, recon_l8, gw, IKB_PIX_L8, gw, gh, IKB_DITHER_NONE, NULL) == IKB_OK);
        uint64_t i4_sum = 0ull;
        for (size_t k = 0u; k < sizeof(recon_l8); k++) i4_sum += recon_l8[k];
        int64_t diff_i4 = (int64_t)i4_sum - (int64_t)src_sum;
        if (diff_i4 < 0) diff_i4 = -diff_i4;
        CHECK(diff_i4 < (int64_t)(gw * gh)); /* < 1.0 gray level mean error */

        CHECK(ikb_pixel_convert(grad_l8, gw, IKB_PIX_L8, fs_i1, 9u, IKB_PIX_I1, gw, gh, IKB_DITHER_FS, alloc) == IKB_OK);
        for (uint16_t y = 0u; y < gh; y++) {
            CHECK(ikb_pixel_row_padding_valid(IKB_PIX_I1, fs_i1 + y * 9u, gw, 9u));
        }
        CHECK(ikb_pixel_convert(fs_i1, 9u, IKB_PIX_I1, recon_l8, gw, IKB_PIX_L8, gw, gh, IKB_DITHER_NONE, NULL) == IKB_OK);
        uint64_t i1_sum = 0ull;
        for (size_t k = 0u; k < sizeof(recon_l8); k++) i1_sum += recon_l8[k];
        int64_t diff_i1 = (int64_t)i1_sum - (int64_t)src_sum;
        if (diff_i1 < 0) diff_i1 = -diff_i1;
        CHECK(diff_i1 < (int64_t)(gw * gh * 2u)); /* < 2.0 gray level mean error even at 1-bit! */
    }

    /* Integer box-area & bilinear scaling */
    {
        const uint8_t quad[16] = {
             10u,  30u, 100u, 140u,
             50u,  70u, 180u, 220u,
             20u,  60u,  80u, 120u,
            100u, 140u, 160u, 200u
        };
        uint8_t box_2x2[4];
        CHECK(ikb_pixel_scale_box_l8(quad, 4u, 4u, 4u, box_2x2, 2u, 2u, 2u) == IKB_OK);
        CHECK(box_2x2[0] == (uint8_t)((10u + 30u + 50u + 70u) / 4u));
        CHECK(box_2x2[1] == (uint8_t)((100u + 140u + 180u + 220u) / 4u));
        CHECK(box_2x2[2] == (uint8_t)((20u + 60u + 100u + 140u) / 4u));
        CHECK(box_2x2[3] == (uint8_t)((80u + 120u + 160u + 200u) / 4u));

        /* Non-integer aspect downsample & upsample preserve constant brightness */
        uint8_t flat[19 * 13];
        memset(flat, 173, sizeof(flat));
        uint8_t out_small[7 * 5];
        uint8_t out_large[31 * 23];
        CHECK(ikb_pixel_scale_box_l8(flat, 19u, 13u, 19u, out_small, 7u, 5u, 7u) == IKB_OK);
        for (size_t k = 0u; k < sizeof(out_small); k++) CHECK(out_small[k] == 173u);

        CHECK(ikb_pixel_scale_bilinear_l8(flat, 19u, 13u, 19u, out_large, 31u, 23u, 31u) == IKB_OK);
        for (size_t k = 0u; k < sizeof(out_large); k++) CHECK(out_large[k] == 173u);
    }
}

int main(void) {
#ifdef IKB_HAVE_SYSTEM_LZ4
    printf("Running test_codec (system liblz4 interop: ENABLED, LZ4 v%s)\n", LZ4_versionString());
#else
    printf("Running test_codec (system liblz4 interop: NOT FOUND)\n");
#endif

    RUN_TEST(test_crc32_vectors_and_combine);
    RUN_TEST(test_packbits_row_independence_and_malformed);
    RUN_TEST(test_lz4_edge_cases_and_attacks);
    RUN_TEST(test_pixel_pack_unpack_dither_and_scale);

    printf("test_codec summary: %d/%d passed\n", g_tests_run - g_tests_failed, g_tests_run);
    return (g_tests_failed == 0) ? 0 : 1;
}
