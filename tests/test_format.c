#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ikb/ikb_book.h"
#include "ikb/ikb_chapter.h"
#include "ikb/ikb_codec.h"
#include "ikb_stdio.h"

#ifndef IKB_TESTDATA_DIR
#define IKB_TESTDATA_DIR "tests/testdata"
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

/* Little-endian test mutation helpers */
static void put_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_u64_le(uint8_t *p, uint64_t v) {
    put_u32_le(p, (uint32_t)(v & 0xFFFFFFFFull));
    put_u32_le(p + 4, (uint32_t)(v >> 32));
}

static uint32_t get_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t get_u64_le(const uint8_t *p) {
    return (uint64_t)get_u32_le(p) | ((uint64_t)get_u32_le(p + 4) << 32);
}

static void reseal_ikc_hdr_crc(uint8_t *ikc) {
    uint32_t crc = ikb_crc32(ikc, 56u);
    put_u32_le(ikc + 0x38u, crc);
}

static void reseal_ikb_hdr_crc(uint8_t *ikb) {
    uint32_t crc = ikb_crc32(ikb, 92u);
    put_u32_le(ikb + 0x5Cu, crc);
}

static uint8_t *read_disk_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) return NULL;
    if (fseeko(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    off_t sz = ftello(fp);
    if (sz < 0 || fseeko(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz == 0u ? 1u : (size_t)sz);
    if (buf == NULL) { fclose(fp); return NULL; }
    if (sz > 0 && fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_len = (size_t)sz;
    return buf;
}

static bool file_exists(const char *path) {
    struct stat sb;
    return stat(path, &sb) == 0;
}

/* -------------------------------------------------------------------------
 * Deterministic builders for the 4 golden files
 * ------------------------------------------------------------------------- */
typedef struct {
    const uint8_t *blobs[4];
    size_t         lens[4];
} test_blob_emit_ctx_t;

static ikb_err_t test_emit_image_cb(uint16_t image_index, ikb_sink_fn write_fn, void *sink, void *ctx) {
    const test_blob_emit_ctx_t *ec = (const test_blob_emit_ctx_t *)ctx;
    if (image_index >= 4u || ec->blobs[image_index] == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    /* Split into two sink calls to exercise streaming sink accumulation & CRC */
    size_t half = ec->lens[image_index] / 2u;
    ikb_err_t err = write_fn(sink, ec->blobs[image_index], half);
    if (err != IKB_OK) return err;
    return write_fn(sink, ec->blobs[image_index] + half, ec->lens[image_index] - half);
}

/* Golden 1: minimal.ikc (RAW text, 0 spans, 0 footnotes, 0 images, write-only dst) */
static bool build_golden_minimal_ikc(ikb_grow_io_t *out_grow) {
    const char *text = "第一章 极简开篇\n墨水屏零依赖格式基准测试。";
    ikc_build_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid   = 101u;
    meta.text_codec    = IKB_CODEC_RAW;
    meta.compute_utf16 = true;
    meta.text          = text;
    meta.text_size     = (uint32_t)strlen(text);

    ikb_io_t dst;
    ikb_grow_io_init(out_grow, true /* write-only: read_at == NULL! */, &dst);
    ikc_header_t hdr;
    return ikc_write(&dst, &meta, NULL, NULL, NULL, &hdr) == IKB_OK;
}

/* Golden 2: rich_illustrated.ikc (LZ4_RAW text, all Span kinds 1..5 & 16..22,
 * nested QUOTE, HR, Footnotes, inline I1 PackBits + block I4 LZ4_RAW, write-only dst) */
static bool build_golden_rich_ikc(ikb_grow_io_t *out_grow) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();

    /* Construct paragraphs covering EVERY v1 semantic feature:
     *   P0: Heading level 1 with inline I1 icon U+FFFC
     *   P1: Empty paragraph with HR (kind=5, len=0)
     *   P2: Nested QUOTE (outer arg=1 over P2..P3, inner arg=2 over P3) + BOLD/ITALIC/UNDERLINE/STRIKE/INLINE_CODE/SUP/SUB + soft break U+2028 + soft hyphen U+00AD
     *   P3: Inner QUOTE paragraph with ALIGN center
     *   P4: CODE_BLOCK with '\t' indentation
     *   P5: Standalone block I4 image U+FFFC
     *   P6: Closing repetitive prose so LZ4_RAW achieves strong compression */
    const char *p0 = "卷一 图文混排 \xEF\xBF\xBC 总览";
    const char *p1 = "";
    const char *p2 = "外层引用：加粗、斜体、下划线、删除线、`code`、x2、H2O\xE2\x80\xA8诗句软换行与 e\xC2\xADink 软连字符。";
    const char *p3 = "内层二级居中引用段落。";
    const char *p4 = "int main(void) {\n\treturn 0;\n}";
    const char *p5 = "\xEF\xBF\xBC";
    const char *p6 = "墨水屏低功耗阅读排版测试段落，重复文本用于验证 LZ4_RAW 压缩与零拷贝加载。墨水屏低功耗阅读排版测试段落，重复文本用于验证 LZ4_RAW 压缩与零拷贝加载。";

    char full_text[2048];
    int n = snprintf(full_text, sizeof(full_text), "%s\n%s\n%s\n%s\n%s\n%s\n%s",
                     p0, p1, p2, p3, p4, p5, p6);
    if (n <= 0 || (size_t)n >= sizeof(full_text)) return false;

    uint32_t off_p0 = 0u;
    uint32_t len_p0 = (uint32_t)strlen(p0);
    uint32_t off_p1 = off_p0 + len_p0 + 1u; /* empty paragraph for HR */
    uint32_t off_p2 = off_p1 + 1u;
    uint32_t len_p2 = (uint32_t)strlen(p2);
    uint32_t off_p3 = off_p2 + len_p2 + 1u;
    uint32_t len_p3 = (uint32_t)strlen(p3);
    uint32_t off_p4 = off_p3 + len_p3 + 1u;
    uint32_t len_p4 = (uint32_t)strlen(p4);
    uint32_t off_p5 = off_p4 + len_p4 + 1u;

    /* Locate inline image U+FFFC inside P0 and inline spans inside P2 */
    const char *img0_ptr = strstr(full_text, "\xEF\xBF\xBC");
    uint32_t img0_off = (uint32_t)(img0_ptr - full_text);
    uint32_t img1_off = off_p5;

    uint32_t off_bold   = (uint32_t)(strstr(full_text, "加粗") - full_text);
    uint32_t off_italic = (uint32_t)(strstr(full_text, "斜体") - full_text);
    uint32_t off_under  = (uint32_t)(strstr(full_text, "下划线") - full_text);
    uint32_t off_strike = (uint32_t)(strstr(full_text, "删除线") - full_text);
    uint32_t off_icode  = (uint32_t)(strstr(full_text, "`code`") - full_text);
    uint32_t off_sup    = (uint32_t)(strstr(full_text, "x2") - full_text) + 1u;
    uint32_t off_sub    = (uint32_t)(strstr(full_text, "H2O") - full_text) + 1u;

    /* Canonical sort order: (text_offset ASC, length DESC, kind ASC, arg ASC) */
    ikb_span_t spans[13];
    memset(spans, 0, sizeof(spans));
    uint32_t sc = 0u;
    spans[sc++] = (ikb_span_t){ off_p0, len_p0, IKB_SPAN_HEADING, 1u, 0u };
    spans[sc++] = (ikb_span_t){ off_p1, 0u,     IKB_SPAN_HR,      0u, 0u };
    spans[sc++] = (ikb_span_t){ off_p2, (off_p3 + len_p3) - off_p2, IKB_SPAN_QUOTE, 1u, 0u };
    spans[sc++] = (ikb_span_t){ off_bold,   6u, IKB_SPAN_BOLD,        0u, 0u };
    spans[sc++] = (ikb_span_t){ off_italic, 6u, IKB_SPAN_ITALIC,      0u, 0u };
    spans[sc++] = (ikb_span_t){ off_under,  9u, IKB_SPAN_UNDERLINE,   0u, 0u };
    spans[sc++] = (ikb_span_t){ off_strike, 9u, IKB_SPAN_STRIKE,      0u, 0u };
    spans[sc++] = (ikb_span_t){ off_icode,  6u, IKB_SPAN_INLINE_CODE, 0u, 0u };
    spans[sc++] = (ikb_span_t){ off_sup,    1u, IKB_SPAN_SUP,         0u, 0u };
    spans[sc++] = (ikb_span_t){ off_sub,    1u, IKB_SPAN_SUB,         0u, 0u };
    /* At off_p3, QUOTE (kind=2, arg=2) and ALIGN (kind=4, arg=CENTER) have identical offset & length -> kind 2 before kind 4! */
    spans[sc++] = (ikb_span_t){ off_p3, len_p3, IKB_SPAN_QUOTE, 2u, 0u };
    spans[sc++] = (ikb_span_t){ off_p3, len_p3, IKB_SPAN_ALIGN, IKB_ALIGN_CENTER, 0u };
    spans[sc++] = (ikb_span_t){ off_p4, len_p4, IKB_SPAN_CODE_BLOCK, 0u, 0u };

    const char *fn0_str = "第一条脚注：包含段内软换行\xE2\x80\xA8第二行说明。";
    const char *fn1_str = "同一锚点上的第二条连续脚注。";
    ikc_footnote_input_t fns[2] = {
        { off_bold + 6u, fn0_str, (uint16_t)strlen(fn0_str), 0u },
        { off_bold + 6u, fn1_str, (uint16_t)strlen(fn1_str), 0u }
    };

    /* Image 0: 9x7 I1 inline icon (odd width -> stride = 2 B, raw = 14 B), encoded with PACKBITS */
    uint8_t img0_raw[2 * 7];
    memset(img0_raw, 0, sizeof(img0_raw));
    for (uint16_t y = 0u; y < 7u; y++) {
        img0_raw[y * 2u + 0u] = 0xAAu;
        img0_raw[y * 2u + 1u] = 0x80u; /* only MSB bit7 used for width=9; bits 6..0 are 0! */
    }
    uint8_t img0_pb[64];
    size_t img0_pb_len = 0u;
    if (ikb_packbits_encode(img0_raw, 2u, 7u, img0_pb, sizeof(img0_pb), &img0_pb_len) != IKB_OK) {
        return false;
    }

    /* Image 1: 17x12 I4 block illustration (odd width -> stride = 9 B, raw = 108 B), encoded with LZ4_RAW */
    uint8_t img1_raw[9 * 12];
    memset(img1_raw, 0, sizeof(img1_raw));
    for (uint16_t y = 0u; y < 12u; y++) {
        for (uint16_t bx = 0u; bx < 8u; bx++) {
            uint8_t q = (uint8_t)((y + bx) & 0x0Fu);
            img1_raw[y * 9u + bx] = (uint8_t)((q << 4) | q);
        }
        img1_raw[y * 9u + 8u] = (uint8_t)(((y & 0x0Fu) << 4)); /* low nibble 0 for x=16! */
    }
    uint8_t img1_lz4[108];
    size_t img1_lz4_len = 0u;
    if (ikb_lz4_encode(img1_raw, sizeof(img1_raw), img1_lz4, sizeof(img1_lz4) - 1u, alloc, &img1_lz4_len) != IKB_OK) {
        return false;
    }

    const char *alt0 = "徽标";
    const char *alt1 = "山居秋暝插图";
    ikc_image_input_t imgs[2];
    memset(imgs, 0, sizeof(imgs));
    imgs[0].text_offset = img0_off;
    imgs[0].orig_w      = 18u;
    imgs[0].orig_h      = 14u;
    imgs[0].enc_w       = 9u;
    imgs[0].enc_h       = 7u;
    imgs[0].stride      = 2u;
    imgs[0].pixel_fmt   = IKB_PIX_I1;
    imgs[0].codec       = IKB_CODEC_PACKBITS;
    imgs[0].flags       = IKB_IMG_FLAG_IS_INLINE | IKB_IMG_FLAG_TRANSPARENT_WHITE;
    imgs[0].alt         = alt0;
    imgs[0].alt_len     = (uint16_t)strlen(alt0);
    imgs[0].raw_size    = sizeof(img0_raw);

    imgs[1].text_offset = img1_off;
    imgs[1].orig_w      = 34u;
    imgs[1].orig_h      = 24u;
    imgs[1].enc_w       = 17u;
    imgs[1].enc_h       = 12u;
    imgs[1].stride      = 9u;
    imgs[1].pixel_fmt   = IKB_PIX_I4;
    imgs[1].codec       = IKB_CODEC_LZ4_RAW;
    imgs[1].flags       = IKB_IMG_FLAG_DITHERED;
    imgs[1].alt         = alt1;
    imgs[1].alt_len     = (uint16_t)strlen(alt1);
    imgs[1].raw_size    = sizeof(img1_raw);

    test_blob_emit_ctx_t ectx;
    memset(&ectx, 0, sizeof(ectx));
    ectx.blobs[0] = img0_pb;  ectx.lens[0] = img0_pb_len;
    ectx.blobs[1] = img1_lz4; ectx.lens[1] = img1_lz4_len;

    ikc_build_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid    = 102u;
    meta.text_codec     = IKB_CODEC_LZ4_RAW;
    meta.compute_utf16  = true;
    meta.text           = full_text;
    meta.text_size      = (uint32_t)n;
    meta.spans          = spans;
    meta.span_count     = sc;
    meta.footnotes      = fns;
    meta.footnote_count = 2u;
    meta.images         = imgs;
    meta.image_count    = 2u;

    ikb_io_t dst;
    ikb_grow_io_init(out_grow, true /* write-only */, &dst);
    ikc_header_t hdr;
    return ikc_write(&dst, &meta, test_emit_image_cb, &ectx, alloc, &hdr) == IKB_OK
        && hdr.text_codec == IKB_CODEC_LZ4_RAW;
}

/* Golden 3: verbatim_missing_img.ikc (TEXT_VERBATIM with \r\n->U+200B+\n, \n\n,
 * mid-paragraph block image U+FFFC, SOURCE_MISSING / HAS_MISSING_IMAGES, astral emoji) */
static bool build_golden_verbatim_ikc(ikb_grow_io_t *out_grow) {
    /* Raw online source stream before inserting U+FFFC:
     * contains \r\n, \n\n, astral emoji U+1F4D6 (📖 = F0 9F 93 96, 2 UTF-16 units), and tab outside code block */
    const char *raw_src = "云端同步标题\n\n第一段含回车\r\n与制表\t及表情📖，段中插图位置在此后面紧跟同段正文。\n\n尾段缺图占位";
    char sanitized[512];
    size_t san_len = 0u;
    if (ikc_sanitize_verbatim_utf8(raw_src, strlen(raw_src), false, sanitized, sizeof(sanitized) - 1u, &san_len) != IKB_OK) {
        return false;
    }
    sanitized[san_len] = '\0';

    /* Insert two U+FFFC placeholders: one mid-paragraph block image (!), one at end */
    const char *marker = "位置在此";
    const char *mpos = strstr(sanitized, marker);
    if (mpos == NULL) return false;
    size_t split1 = (size_t)(mpos - sanitized) + strlen(marker);

    char final_text[600];
    size_t cur = 0u;
    memcpy(final_text + cur, sanitized, split1); cur += split1;
    uint32_t img0_off = (uint32_t)cur;
    memcpy(final_text + cur, "\xEF\xBF\xBC", 3u); cur += 3u;
    memcpy(final_text + cur, sanitized + split1, san_len - split1); cur += (san_len - split1);
    uint32_t img1_off = (uint32_t)cur;
    memcpy(final_text + cur, "\xEF\xBF\xBC", 3u); cur += 3u;

    uint32_t h_len = (uint32_t)(strstr(final_text, "\n\n") - final_text);
    ikb_span_t hspan = { 0u, h_len, IKB_SPAN_HEADING, 2u, 0u };

    /* Image 0: mid-paragraph block image (RAW 4x4 L8 = 16 B) */
    uint8_t l8_4x4[16];
    for (uint32_t i = 0u; i < 16u; i++) l8_4x4[i] = (uint8_t)(i * 17u);

    /* Image 1: temporarily missing source image -> PIX_NONE + SOURCE_MISSING */
    const char *alt0 = "段中插图";
    const char *alt1 = "待补全离线插图";
    ikc_image_input_t imgs[2];
    memset(imgs, 0, sizeof(imgs));
    imgs[0].text_offset = img0_off;
    imgs[0].orig_w      = 400u;
    imgs[0].orig_h      = 300u;
    imgs[0].enc_w       = 4u;
    imgs[0].enc_h       = 4u;
    imgs[0].stride      = 4u;
    imgs[0].pixel_fmt   = IKB_PIX_L8;
    imgs[0].codec       = IKB_CODEC_RAW;
    imgs[0].flags       = 0u; /* block image in middle of paragraph! */
    imgs[0].alt         = alt0;
    imgs[0].alt_len     = (uint16_t)strlen(alt0);
    imgs[0].raw_size    = sizeof(l8_4x4);

    imgs[1].text_offset = img1_off;
    imgs[1].orig_w      = 600u;
    imgs[1].orig_h      = 400u;
    imgs[1].pixel_fmt   = IKB_PIX_NONE;
    imgs[1].codec       = IKB_CODEC_RAW;
    imgs[1].flags       = IKB_IMG_FLAG_SOURCE_MISSING;
    imgs[1].alt         = alt1;
    imgs[1].alt_len     = (uint16_t)strlen(alt1);

    test_blob_emit_ctx_t ectx;
    memset(&ectx, 0, sizeof(ectx));
    ectx.blobs[0] = l8_4x4;
    ectx.lens[0]  = sizeof(l8_4x4);

    ikc_build_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid   = 104u;
    meta.flags         = IKC_FLAG_TEXT_VERBATIM;
    meta.text_codec    = IKB_CODEC_RAW;
    meta.compute_utf16 = true;
    meta.text          = final_text;
    meta.text_size     = (uint32_t)cur;
    meta.spans         = &hspan;
    meta.span_count    = 1u;
    meta.images        = imgs;
    meta.image_count   = 2u;

    ikb_io_t dst;
    ikb_grow_io_init(out_grow, true /* write-only */, &dst);
    ikc_header_t hdr;
    return ikc_write(&dst, &meta, test_emit_image_cb, &ectx, ikb_stdio_alloc_ptr(), &hdr) == IKB_OK
        && (hdr.flags & IKC_FLAG_HAS_MISSING_IMAGES) != 0u;
}

/* Golden 4: sample_book.ikb (Metadata + I4 Cover + Multi-level TOC + 3 embedded chapters + 1 missing chapter) */
static bool build_golden_sample_book(const ikb_grow_io_t *ch0,
                                     const ikb_grow_io_t *ch1,
                                     const ikb_grow_io_t *ch3,
                                     ikb_grow_io_t *out_book) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();

    uint8_t meta_tlv[512];
    size_t meta_len = 0u;
    const char *title = "InkBook 规范一致性示例电子书";
    const char *auth1 = "韩工";
    const char *auth2 = "InkBook 工作组";
    const char *lang  = "zh-CN";
    const char *bid   = "urn:uuid:12345678-1234-5678-1234-567812345678";
    const char *gen   = "libikb/1.0";

    if (ikb_meta_append_str(meta_tlv, sizeof(meta_tlv), &meta_len, IKB_META_TITLE, title, strlen(title)) != IKB_OK
        || ikb_meta_append_str(meta_tlv, sizeof(meta_tlv), &meta_len, IKB_META_AUTHOR, auth1, strlen(auth1)) != IKB_OK
        || ikb_meta_append_str(meta_tlv, sizeof(meta_tlv), &meta_len, IKB_META_AUTHOR, auth2, strlen(auth2)) != IKB_OK
        || ikb_meta_append_str(meta_tlv, sizeof(meta_tlv), &meta_len, IKB_META_LANG, lang, strlen(lang)) != IKB_OK
        || ikb_meta_append_str(meta_tlv, sizeof(meta_tlv), &meta_len, IKB_META_BOOK_ID, bid, strlen(bid)) != IKB_OK
        || ikb_meta_append_str(meta_tlv, sizeof(meta_tlv), &meta_len, IKB_META_GENERATOR, gen, strlen(gen)) != IKB_OK
        || ikb_meta_append_u64(meta_tlv, sizeof(meta_tlv), &meta_len, IKB_META_CREATED_AT, 1798588800ull) != IKB_OK) {
        return false;
    }

    /* 16x16 I4 cover (stride = 8, raw = 128 B) */
    uint8_t cover_raw[8 * 16];
    for (uint16_t y = 0u; y < 16u; y++) {
        for (uint16_t bx = 0u; bx < 8u; bx++) {
            uint8_t q0 = (uint8_t)((y + bx * 2u) & 0x0Fu);
            uint8_t q1 = (uint8_t)((y + bx * 2u + 1u) & 0x0Fu);
            cover_raw[y * 8u + bx] = (uint8_t)((q0 << 4) | q1);
        }
    }
    ikb_cover_input_t cover;
    memset(&cover, 0, sizeof(cover));
    cover.orig_w    = 160u;
    cover.orig_h    = 160u;
    cover.enc_w     = 16u;
    cover.enc_h     = 16u;
    cover.stride    = 8u;
    cover.pixel_fmt = IKB_PIX_I4;
    cover.codec     = IKB_CODEC_RAW;
    cover.data      = cover_raw;
    cover.data_size = sizeof(cover_raw);

    const char *t0 = "第一章 极简开篇";
    const char *t1 = "第二章 富文本与插图";
    const char *t1_sub = "引用与代码小节";
    const char *t2 = "第三章 尚未缓存章节";
    const char *t3 = "第四章 云端等长同步与缺图";
    ikb_toc_input_t toc[5] = {
        { 0u, 0u,  t0,     (uint16_t)strlen(t0),     0u, 0u },
        { 1u, 0u,  t1,     (uint16_t)strlen(t1),     0u, 0u },
        { 1u, 33u, t1_sub, (uint16_t)strlen(t1_sub), 1u, 0u }, /* points to start of P2 after P0(30B)+\n+P1(0B)+\n = 32? wait: compute dynamically! */
        { 2u, 0u,  t2,     (uint16_t)strlen(t2),     0u, 0u }, /* missing chapter -> text_offset MUST be 0 */
        { 3u, 0u,  t3,     (uint16_t)strlen(t3),     0u, 0u }
    };
    /* Compute exact P2 start offset in ch1: strlen("卷一 图文混排 \xEF\xBF\xBC 总览") + 2 = 27 + 2 = 29 */
    toc[2].text_offset = (uint32_t)strlen("卷一 图文混排 \xEF\xBF\xBC 总览") + 2u;

    ikb_book_meta_buf_t mbuf = { meta_tlv, (uint32_t)meta_len, 0u };
    ikb_io_t dst;
    ikb_grow_io_init(out_book, true /* write-only dst! */, &dst);

    ikb_merger_t m;
    if (ikb_merge_begin(&m, &dst, &mbuf, &cover, toc, 5u, 4u, alloc) != IKB_OK) {
        return false;
    }

    ikb_mem_io_t m0, m1, m3;
    ikb_io_t io0, io1, io3;
    ikb_mem_io_init_ro(&m0, ch0->data, ch0->size, &io0);
    ikb_mem_io_init_ro(&m1, ch1->data, ch1->size, &io1);
    ikb_mem_io_init_ro(&m3, ch3->data, ch3->size, &io3);

    if (ikb_merge_add_ikc(&m, &io0, true) != IKB_OK
        || ikb_merge_add_ikc(&m, &io1, true) != IKB_OK
        || ikb_merge_add_missing(&m, 103u, 4096u) != IKB_OK
        || ikb_merge_add_ikc(&m, &io3, true) != IKB_OK
        || ikb_merge_finish(&m) != IKB_OK) {
        ikb_merge_abort(&m);
        return false;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * Test 1: Golden file byte-for-byte determinism
 * ------------------------------------------------------------------------- */
static void test_golden_determinism(void) {
    ikb_grow_io_t g_min, g_rich, g_verb, g_book;
    CHECK(build_golden_minimal_ikc(&g_min));
    CHECK(build_golden_rich_ikc(&g_rich));
    CHECK(build_golden_verbatim_ikc(&g_verb));
    CHECK(build_golden_sample_book(&g_min, &g_rich, &g_verb, &g_book));

    const struct { const char *name; const ikb_grow_io_t *g; } items[4] = {
        { "minimal.ikc",              &g_min  },
        { "rich_illustrated.ikc",     &g_rich },
        { "verbatim_missing_img.ikc", &g_verb },
        { "sample_book.ikb",          &g_book }
    };

    const char *write_golden = getenv("IKB_WRITE_GOLDEN");
    if (write_golden != NULL && strcmp(write_golden, "1") == 0) {
        (void)mkdir(IKB_TESTDATA_DIR, 0755);
        for (size_t i = 0u; i < 4u; i++) {
            char path[1024];
            (void)snprintf(path, sizeof(path), "%s/%s", IKB_TESTDATA_DIR, items[i].name);
            CHECK(ikb_atomic_write_buf(path, items[i].g->data, items[i].g->size) == IKB_OK);
        }
    }

    for (size_t i = 0u; i < 4u; i++) {
        char path[1024];
        (void)snprintf(path, sizeof(path), "%s/%s", IKB_TESTDATA_DIR, items[i].name);
        size_t disk_len = 0u;
        uint8_t *disk = read_disk_file(path, &disk_len);
        CHECK(disk != NULL);
        CHECK(disk_len == items[i].g->size);
        CHECK(memcmp(disk, items[i].g->data, disk_len) == 0);
        free(disk);
    }

    ikb_grow_io_free(&g_min);
    ikb_grow_io_free(&g_rich);
    ikb_grow_io_free(&g_verb);
    ikb_grow_io_free(&g_book);
}

/* -------------------------------------------------------------------------
 * Test 2: Rich IKC1 roundtrip, scratch_alloc fallback, and passthrough JPEG/PNG
 * ------------------------------------------------------------------------- */
static void test_ikc_roundtrip_and_views(void) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_grow_io_t g_rich;
    CHECK(build_golden_rich_ikc(&g_rich));

    ikb_mem_io_t mio;
    ikb_io_t io;
    ikb_mem_io_init_ro(&mio, g_rich.data, g_rich.size, &io);

    ikc_reader_t cr;
    CHECK(ikc_open(&cr, &io, NULL) == IKB_OK);
    CHECK(cr.hdr.chapter_uid == 102u);
    CHECK(cr.hdr.text_codec == IKB_CODEC_LZ4_RAW);
    CHECK(cr.hdr.span_count == 13u);
    CHECK(cr.hdr.footnote_count == 2u);
    CHECK(cr.hdr.image_count == 2u);
    CHECK((cr.hdr.flags & (IKC_FLAG_HAS_SPANS | IKC_FLAG_HAS_FOOTNOTES | IKC_FLAG_HAS_IMAGES))
          == (IKC_FLAG_HAS_SPANS | IKC_FLAG_HAS_FOOTNOTES | IKC_FLAG_HAS_IMAGES));
    CHECK((cr.hdr.flags & IKC_FLAG_HAS_MISSING_IMAGES) == 0u);

    /* Pass scratch_alloc == NULL to test automatic fallback to alloc on LZ4_RAW chapter! */
    void *owner = NULL;
    ikc_chapter_view_t view;
    CHECK(ikc_load_meta_and_text(&cr, alloc, NULL /* fallback to alloc */, &owner, &view) == IKB_OK);
    CHECK(owner != NULL);

    ikb_span_t sp;
    CHECK(ikc_view_span(&view, 0u, &sp) == IKB_OK && sp.kind == IKB_SPAN_HEADING && sp.arg == 1u);
    CHECK(ikc_view_span(&view, 1u, &sp) == IKB_OK && sp.kind == IKB_SPAN_HR && sp.length == 0u);
    CHECK(ikc_view_span(&view, 13u, &sp) == IKB_ERR_INVALID_ARG);

    ikb_footnote_t fn0, fn1;
    const char *ft0 = NULL, *ft1 = NULL;
    CHECK(ikc_view_footnote(&view, 0u, &fn0, &ft0) == IKB_OK);
    CHECK(ikc_view_footnote(&view, 1u, &fn1, &ft1) == IKB_OK);
    CHECK(fn0.text_offset == fn1.text_offset);
    CHECK(memcmp(ft0, "第一条脚注", strlen("第一条脚注")) == 0);

    /* Decode both native images: I1+PackBits (zero-heap scratch_alloc == NULL!) and I4+LZ4_RAW */
    ikb_image_info_t img0, img1;
    const char *alt0 = NULL, *alt1 = NULL;
    CHECK(ikc_view_image(&view, 0u, &img0, &alt0) == IKB_OK);
    CHECK(ikc_view_image(&view, 1u, &img1, &alt1) == IKB_OK);
    CHECK(img0.alt_len == strlen("徽标") && memcmp(alt0, "徽标", img0.alt_len) == 0);
    CHECK(img1.alt_len == strlen("山居秋暝插图") && memcmp(alt1, "山居秋暝插图", img1.alt_len) == 0);

    uint8_t dec0_l8[9 * 7];
    CHECK(ikc_decode_image(&cr, &img0, NULL /* zero-heap PackBits! */, IKB_PIX_L8, IKB_DITHER_NONE, dec0_l8, sizeof(dec0_l8)) == IKB_OK);
    CHECK(dec0_l8[0] == 0xFFu && dec0_l8[1] == 0x00u && dec0_l8[8] == 0xFFu);

    uint8_t dec1_l8[17 * 12];
    CHECK(ikc_decode_image(&cr, &img1, alloc, IKB_PIX_L8, IKB_DITHER_NONE, dec1_l8, sizeof(dec1_l8)) == IKB_OK);
    CHECK(dec1_l8[0] == 0x00u && dec1_l8[2] == 0x11u);

    alloc->free(alloc->ctx, owner);
    ikb_grow_io_free(&g_rich);

    /* Passthrough JPEG & PNG + intentional PIX_NONE without SOURCE_MISSING */
    const uint8_t fake_jpg[8] = { 0xFFu, 0xD8u, 0xFFu, 0xE0u, 0x00u, 0x02u, 0xFFu, 0xD9u };
    const char *jtext = "\xEF\xBF\xBC\n\xEF\xBF\xBC";
    ikc_image_input_t jimgs[2];
    memset(jimgs, 0, sizeof(jimgs));
    jimgs[0].text_offset = 0u;
    jimgs[0].enc_w       = 320u;
    jimgs[0].enc_h       = 240u;
    jimgs[0].pixel_fmt   = IKB_PIX_JPEG;
    jimgs[0].codec       = IKB_CODEC_RAW;
    jimgs[0].raw_size    = sizeof(fake_jpg);

    jimgs[1].text_offset = 4u;
    jimgs[1].orig_w      = 100u;
    jimgs[1].orig_h      = 80u;
    jimgs[1].pixel_fmt   = IKB_PIX_NONE; /* intentional stripped image: NO SOURCE_MISSING */

    test_blob_emit_ctx_t jctx;
    memset(&jctx, 0, sizeof(jctx));
    jctx.blobs[0] = fake_jpg;
    jctx.lens[0]  = sizeof(fake_jpg);

    ikc_build_meta_t jmeta;
    memset(&jmeta, 0, sizeof(jmeta));
    jmeta.chapter_uid = 999u;
    jmeta.text_codec  = IKB_CODEC_LZ4_RAW; /* < 13 B text -> auto-fallbacks to RAW! */
    jmeta.text        = jtext;
    jmeta.text_size   = (uint32_t)strlen(jtext);
    jmeta.images      = jimgs;
    jmeta.image_count = 2u;

    ikb_grow_io_t gj;
    ikb_io_t jdst;
    ikb_grow_io_init(&gj, false, &jdst);
    ikc_header_t jhdr;
    CHECK(ikc_write(&jdst, &jmeta, test_emit_image_cb, &jctx, alloc, &jhdr) == IKB_OK);
    CHECK(jhdr.text_codec == IKB_CODEC_RAW); /* auto fallback verified! */
    CHECK((jhdr.flags & IKC_FLAG_HAS_MISSING_IMAGES) == 0u);

    ikc_reader_t jcr;
    CHECK(ikc_open(&jcr, &jdst, NULL) == IKB_OK);
    void *jowner = NULL;
    ikc_chapter_view_t jview;
    CHECK(ikc_load_meta_and_text(&jcr, alloc, alloc, &jowner, &jview) == IKB_OK);
    ikb_image_info_t jinfo0, jinfo1;
    CHECK(ikc_view_image(&jview, 0u, &jinfo0, NULL) == IKB_OK);
    CHECK(ikc_view_image(&jview, 1u, &jinfo1, NULL) == IKB_OK);

    uint8_t jblob[8];
    CHECK(ikc_read_image_blob(&jcr, &jinfo0, jblob, sizeof(jblob)) == IKB_OK);
    CHECK(memcmp(jblob, fake_jpg, sizeof(fake_jpg)) == 0);
    uint8_t dummy_pix[16];
    CHECK(ikc_decode_image(&jcr, &jinfo0, alloc, IKB_PIX_L8, IKB_DITHER_NONE, dummy_pix, sizeof(dummy_pix)) == IKB_ERR_UNSUPPORTED);
    CHECK(ikc_decode_image(&jcr, &jinfo1, alloc, IKB_PIX_L8, IKB_DITHER_NONE, dummy_pix, sizeof(dummy_pix)) == IKB_ERR_NOT_FOUND);

    alloc->free(alloc->ctx, jowner);
    ikb_grow_io_free(&gj);

    /* Regression: inline span starting at byte offset 0 of a chapter (both pass and '\n' crossing reject!) */
    {
        const char *zero_text = "加粗标题\n第二段正文内容";
        const ikb_span_t zspans_ok[2] = {
            { 0u, (uint32_t)strlen("加粗标题"), IKB_SPAN_HEADING, 2u, 0u },
            { 0u, (uint32_t)strlen("加粗标题"), IKB_SPAN_BOLD,    0u, 0u }
        };
        ikc_build_meta_t zmeta;
        memset(&zmeta, 0, sizeof(zmeta));
        zmeta.chapter_uid = 1001u;
        zmeta.text_codec  = IKB_CODEC_RAW;
        zmeta.text        = zero_text;
        zmeta.text_size   = (uint32_t)strlen(zero_text);
        zmeta.spans       = zspans_ok;
        zmeta.span_count  = 2u;

        ikb_grow_io_t gz;
        ikb_io_t zdst;
        ikb_grow_io_init(&gz, false, &zdst);
        ikc_header_t zhdr;
        CHECK(ikc_write(&zdst, &zmeta, NULL, NULL, alloc, &zhdr) == IKB_OK);

        ikc_reader_t zcr;
        CHECK(ikc_open(&zcr, &zdst, NULL) == IKB_OK);
        void *zowner = NULL;
        ikc_chapter_view_t zview;
        CHECK(ikc_load_meta_and_text(&zcr, alloc, alloc, &zowner, &zview) == IKB_OK);
        ikb_span_t zsp;
        CHECK(ikc_view_span(&zview, 1u, &zsp) == IKB_OK && zsp.text_offset == 0u && zsp.kind == IKB_SPAN_BOLD);
        alloc->free(alloc->ctx, zowner);
        ikb_grow_io_free(&gz);

        /* Crossing '\n' at offset 0 MUST still be rejected with IKB_ERR_FORMAT */
        const ikb_span_t zspan_bad = { 0u, (uint32_t)strlen(zero_text), IKB_SPAN_BOLD, 0u, 0u };
        zmeta.spans      = &zspan_bad;
        zmeta.span_count = 1u;
        ikb_grow_io_init(&gz, false, &zdst);
        CHECK(ikc_write(&zdst, &zmeta, NULL, NULL, alloc, &zhdr) == IKB_ERR_FORMAT);
        ikb_grow_io_free(&gz);
    }
}

/* -------------------------------------------------------------------------
 * Test 3: TEXT_VERBATIM rules, sanitization, and ext_utf16 offset formula
 * ------------------------------------------------------------------------- */
static void test_verbatim_and_ext_utf16(void) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_grow_io_t g_verb;
    CHECK(build_golden_verbatim_ikc(&g_verb));

    ikb_mem_io_t mio;
    ikb_io_t io;
    ikb_mem_io_init_ro(&mio, g_verb.data, g_verb.size, &io);

    ikc_reader_t cr;
    CHECK(ikc_open(&cr, &io, NULL) == IKB_OK);
    CHECK((cr.hdr.flags & IKC_FLAG_TEXT_VERBATIM) != 0u);
    CHECK((cr.hdr.flags & IKC_FLAG_HAS_MISSING_IMAGES) != 0u);

    void *owner = NULL;
    ikc_chapter_view_t view;
    CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_OK);

    /* Total UTF-16 units in view.text includes 2 U+FFFC placeholders (1 unit each),
     * so total ext_utf16 at end of chapter MUST equal char_count_utf16 - 2! */
    uint32_t end_ext_u16 = 0u;
    CHECK(ikc_utf8_to_ext_utf16(&view, view.text_size, &end_ext_u16) == IKB_OK);
    CHECK(end_ext_u16 + 2u == cr.hdr.char_count_utf16);

    /* Verify roundtrip at every UTF-8 codepoint boundary (before/after U+FFFC share ext_utf16) */
    ikb_image_info_t img0, img1;
    CHECK(ikc_view_image(&view, 0u, &img0, NULL) == IKB_OK);
    CHECK(ikc_view_image(&view, 1u, &img1, NULL) == IKB_OK);
    CHECK((img1.flags & IKB_IMG_FLAG_SOURCE_MISSING) != 0u);

    uint32_t e_before = 0u, e_after = 0u;
    CHECK(ikc_utf8_to_ext_utf16(&view, img0.text_offset, &e_before) == IKB_OK);
    CHECK(ikc_utf8_to_ext_utf16(&view, img0.text_offset + 3u, &e_after) == IKB_OK);
    CHECK(e_before == e_after);

    uint32_t back_u8 = 0u;
    CHECK(ikc_ext_utf16_to_utf8(&view, e_before, &back_u8) == IKB_OK);
    CHECK(back_u8 == img0.text_offset);

    for (uint32_t ext = 0u; ext <= end_ext_u16; ext++) {
        uint32_t u8 = 0u;
        CHECK(ikc_ext_utf16_to_utf8(&view, ext, &u8) == IKB_OK);
        uint32_t ext2 = 0u;
        CHECK(ikc_utf8_to_ext_utf16(&view, u8, &ext2) == IKB_OK);
        /* ext2 matches ext unless ext landed on the 2nd UTF-16 surrogate of 📖 (snapped by 1) */
        CHECK(ext2 == ext || ext2 + 1u == ext);
    }

    /* Without TEXT_VERBATIM, a mid-paragraph block image MUST be rejected! */
    const char *bad_mid_block = "前半段\xEF\xBF\xBC后半段";
    uint8_t pix[4] = { 0u, 0u, 0u, 0u };
    ikc_image_input_t bimg;
    memset(&bimg, 0, sizeof(bimg));
    bimg.text_offset = 9u;
    bimg.enc_w       = 2u;
    bimg.enc_h       = 2u;
    bimg.stride      = 2u;
    bimg.pixel_fmt   = IKB_PIX_L8;
    bimg.codec       = IKB_CODEC_RAW;
    bimg.flags       = 0u; /* block image! */
    bimg.raw_size    = 4u;
    test_blob_emit_ctx_t bctx = { { pix, NULL, NULL, NULL }, { 4u, 0u, 0u, 0u } };
    ikc_build_meta_t bmeta;
    memset(&bmeta, 0, sizeof(bmeta));
    bmeta.chapter_uid = 1u;
    bmeta.flags       = 0u; /* NOT verbatim */
    bmeta.text        = bad_mid_block;
    bmeta.text_size   = (uint32_t)strlen(bad_mid_block);
    bmeta.images      = &bimg;
    bmeta.image_count = 1u;

    ikb_grow_io_t gbad;
    ikb_io_t bad_dst;
    ikb_grow_io_init(&gbad, false, &bad_dst);
    CHECK(ikc_write(&bad_dst, &bmeta, test_emit_image_cb, &bctx, alloc, NULL) == IKB_ERR_FORMAT);

    alloc->free(alloc->ctx, owner);
    ikb_grow_io_free(&gbad);
    ikb_grow_io_free(&g_verb);
}

/* -------------------------------------------------------------------------
 * Test 4: IKB1 streaming zero-heap >256 B UTF-8 truncation, cover, missing chapters
 * ------------------------------------------------------------------------- */
typedef struct {
    uint32_t count;
    uint32_t author_count;
    bool     saw_truncated_desc;
    uint16_t desc_slice_len;
    uint16_t desc_total_len;
    char     first_title[64];
} stream_meta_check_t;

static bool check_meta_stream_cb(uint16_t tag, const uint8_t *val, uint16_t slice_len,
                                 uint16_t total_len, bool truncated, void *ctx_ptr) {
    stream_meta_check_t *st = (stream_meta_check_t *)ctx_ptr;
    st->count++;
    if (tag == IKB_META_TITLE) {
        size_t n = (slice_len < sizeof(st->first_title) - 1u) ? slice_len : (sizeof(st->first_title) - 1u);
        memcpy(st->first_title, val, n);
        st->first_title[n] = '\0';
    } else if (tag == IKB_META_AUTHOR) {
        st->author_count++;
    } else if (tag == IKB_META_DESCRIPTION) {
        st->saw_truncated_desc = truncated;
        st->desc_slice_len     = slice_len;
        st->desc_total_len     = total_len;
    }
    return true;
}

typedef struct {
    uint32_t count;
    bool     saw_truncated;
    uint16_t trunc_slice_len;
} stream_toc_check_t;

static bool check_toc_stream_cb(uint32_t toc_index, const ikb_toc_entry_t *entry,
                                const char *title, uint16_t slice_len, bool truncated, void *ctx_ptr) {
    (void)toc_index;
    (void)entry;
    (void)title;
    stream_toc_check_t *st = (stream_toc_check_t *)ctx_ptr;
    st->count++;
    if (truncated) {
        st->saw_truncated   = true;
        st->trunc_slice_len = slice_len;
    }
    return true;
}

static bool abort_first_cb(uint16_t tag, const uint8_t *val, uint16_t slice_len,
                           uint16_t total_len, bool truncated, void *ctx_ptr) {
    (void)tag; (void)val; (void)slice_len; (void)total_len; (void)truncated; (void)ctx_ptr;
    return false;
}

static void test_ikb_streaming_truncation_cover_and_missing(void) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_grow_io_t g_min;
    CHECK(build_golden_minimal_ikc(&g_min));

    /* Craft a 300-byte CJK description where byte 255 is the 1st byte of the 86th 3-byte CJK char
     * (85 * 3 = 255 -> 256th byte splits the 86th char, so UTF-8 safe slice_len MUST be 255!),
     * and a >256 B TOC title where bytes 254..257 hold a 4-byte emoji 📖 (62 ASCII + 64*3 CJK = 254 -> slice_len MUST be 254!). */
    char long_desc[301];
    for (size_t i = 0u; i < 100u; i++) {
        memcpy(long_desc + i * 3u, "墨", 3u);
    }
    long_desc[300] = '\0';

    char long_toc_title[263];
    memset(long_toc_title, 'A', 62u);
    for (size_t i = 0u; i < 64u; i++) {
        memcpy(long_toc_title + 62u + i * 3u, "章", 3u);
    }
    /* Offset is now 62 + 192 = 254; place two 4-byte emojis 📖 (F0 9F 93 96) -> total 262 bytes! */
    memcpy(long_toc_title + 254u, "📖📖", 8u);
    long_toc_title[262] = '\0';

    uint8_t meta_buf[1024];
    size_t meta_len = 0u;
    /* Include duplicate single-value TITLE to test §5.3 "first wins", plus two AUTHORs */
    CHECK(ikb_meta_append_str(meta_buf, sizeof(meta_buf), &meta_len, IKB_META_TITLE, "首书名", strlen("首书名")) == IKB_OK);
    CHECK(ikb_meta_append_str(meta_buf, sizeof(meta_buf), &meta_len, IKB_META_TITLE, "重复书名应忽略", strlen("重复书名应忽略")) == IKB_OK);
    CHECK(ikb_meta_append_str(meta_buf, sizeof(meta_buf), &meta_len, IKB_META_AUTHOR, "作者甲", strlen("作者甲")) == IKB_OK);
    CHECK(ikb_meta_append_str(meta_buf, sizeof(meta_buf), &meta_len, IKB_META_AUTHOR, "作者乙", strlen("作者乙")) == IKB_OK);
    CHECK(ikb_meta_append_str(meta_buf, sizeof(meta_buf), &meta_len, IKB_META_DESCRIPTION, long_desc, 300u) == IKB_OK);

    uint8_t cover_i4[8 * 8];
    memset(cover_i4, 0x3Cu, sizeof(cover_i4));
    ikb_cover_input_t cover = { 16u, 8u, 16u, 8u, 8u, IKB_PIX_I4, IKB_CODEC_RAW, 0u, cover_i4, sizeof(cover_i4) };

    ikb_toc_input_t tocs[2] = {
        { 0u, 0u, long_toc_title, 262u, 0u, 0u },
        { 1u, 0u, "缺章目录", (uint16_t)strlen("缺章目录"), 0u, 0u }
    };

    ikb_book_meta_buf_t mbuf = { meta_buf, (uint32_t)meta_len, 0u };
    ikb_grow_io_t g_book;
    ikb_io_t dst;
    ikb_grow_io_init(&g_book, false, &dst);

    ikb_merger_t m;
    CHECK(ikb_merge_begin(&m, &dst, &mbuf, &cover, tocs, 2u, 2u, alloc) == IKB_OK);
    ikb_mem_io_t ch_mio;
    ikb_io_t ch_io;
    ikb_mem_io_init_ro(&ch_mio, g_min.data, g_min.size, &ch_io);
    CHECK(ikb_merge_add_ikc(&m, &ch_io, true) == IKB_OK);
    CHECK(ikb_merge_add_missing(&m, 777u, 1234u) == IKB_OK);
    CHECK(ikb_merge_finish(&m) == IKB_OK);

    ikb_reader_t br;
    CHECK(ikb_open(&br, &dst, NULL) == IKB_OK);
    CHECK((br.hdr.flags & (IKB_FLAG_HAS_COVER | IKB_FLAG_HAS_TOC | IKB_FLAG_HAS_MISSING_CHAPTERS))
          == (IKB_FLAG_HAS_COVER | IKB_FLAG_HAS_TOC | IKB_FLAG_HAS_MISSING_CHAPTERS));

    /* 1. Buffered mode (scratch_alloc != NULL): NO truncation */
    stream_meta_check_t m_buffered;
    memset(&m_buffered, 0, sizeof(m_buffered));
    CHECK(ikb_read_meta(&br, alloc, check_meta_stream_cb, &m_buffered) == IKB_OK);
    CHECK(strcmp(m_buffered.first_title, "首书名") == 0);
    CHECK(m_buffered.author_count == 2u);
    CHECK(!m_buffered.saw_truncated_desc && m_buffered.desc_slice_len == 300u && m_buffered.desc_total_len == 300u);

    /* 2. Zero-heap 2-pass streaming mode (scratch_alloc == NULL): exact UTF-8 codepoint truncation! */
    stream_meta_check_t m_stream;
    memset(&m_stream, 0, sizeof(m_stream));
    CHECK(ikb_read_meta(&br, NULL, check_meta_stream_cb, &m_stream) == IKB_OK);
    CHECK(strcmp(m_stream.first_title, "首书名") == 0);
    CHECK(m_stream.author_count == 2u);
    CHECK(m_stream.saw_truncated_desc && m_stream.desc_slice_len == 255u && m_stream.desc_total_len == 300u);

    CHECK(ikb_read_meta(&br, NULL, abort_first_cb, NULL) == IKB_ERR_ABORTED);

    stream_toc_check_t t_stream;
    memset(&t_stream, 0, sizeof(t_stream));
    CHECK(ikb_read_toc(&br, NULL, check_toc_stream_cb, &t_stream) == IKB_OK);
    CHECK(t_stream.count == 2u && t_stream.saw_truncated && t_stream.trunc_slice_len == 254u);

    /* 3. Cover zero-heap decode (I4 -> L8) */
    ikb_cover_hdr_t chdr;
    uint8_t cover_l8[16 * 8];
    CHECK(ikb_decode_cover(&br, NULL, IKB_PIX_L8, IKB_DITHER_NONE, &chdr, cover_l8, sizeof(cover_l8)) == IKB_OK);
    CHECK(chdr.enc_w == 16u && chdr.enc_h == 8u && cover_l8[0] == 0x33u && cover_l8[1] == 0xCCu);

    /* 4. Chapter index, find_by_uid, and missing chapter IKB_ERR_NOT_FOUND */
    CHECK(ikb_verify_index(&br) == IKB_OK);
    CHECK(ikb_verify_index_uids(&br, alloc) == IKB_OK);

    uint32_t found_idx = 0u;
    ikb_chapter_entry_t found_ce;
    CHECK(ikb_find_chapter_by_uid(&br, 777u, &found_idx, &found_ce) == IKB_OK);
    CHECK(found_idx == 1u && ikb_chapter_entry_is_missing(&found_ce) && found_ce.text_raw_size == 1234u);
    CHECK(ikb_find_chapter_by_uid(&br, 99999u, NULL, NULL) == IKB_ERR_NOT_FOUND);

    ikc_reader_t ch_missing;
    CHECK(ikb_open_chapter(&br, 1u, &ch_missing) == IKB_ERR_NOT_FOUND);
    ikc_reader_t ch_ok;
    CHECK(ikb_open_chapter(&br, 0u, &ch_ok) == IKB_OK && ch_ok.hdr.chapter_uid == 101u);

    ikb_grow_io_free(&g_min);
    ikb_grow_io_free(&g_book);
}

/* -------------------------------------------------------------------------
 * Test 5: CLI tools (ikb-inspect --verify/--extract & ikb-merge --pack/--split)
 *         and zero-transcode byte-identity proof + §6.3 atomic recovery
 * ------------------------------------------------------------------------- */
#if defined(IKB_INSPECT_BIN) && defined(IKB_MERGE_BIN)
static int run_cmd_argv(char *const argv[]) {
    (void)fflush(stdout);
    (void)fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        /* Redirect stdout to /dev/null to keep test output concise */
        FILE *null_out = freopen("/dev/null", "w", stdout);
        (void)null_out;
        execv(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}
#endif

static void test_cli_zero_transcode_and_recovery(void) {
    char tmp_tpl[128];
    (void)snprintf(tmp_tpl, sizeof(tmp_tpl), "/tmp/inkbook_test_%ld", (long)getpid());
    {
        char clean_cmd[160];
        (void)snprintf(clean_cmd, sizeof(clean_cmd), "rm -rf '%s'", tmp_tpl);
        (void)system(clean_cmd);
    }
    CHECK(mkdir(tmp_tpl, 0700) == 0);
    const char *tmp_dir = tmp_tpl;

    ikb_grow_io_t g_min, g_rich, g_verb;
    CHECK(build_golden_minimal_ikc(&g_min));
    CHECK(build_golden_rich_ikc(&g_rich));
    CHECK(build_golden_verbatim_ikc(&g_verb));

    char p_ch0[512], p_ch1[512], p_ch3[512], p_cover[512], p_book[512], p_split[512], p_ext[512];
    (void)snprintf(p_ch0,   sizeof(p_ch0),   "%s/c0.ikc", tmp_dir);
    (void)snprintf(p_ch1,   sizeof(p_ch1),   "%s/c1.ikc", tmp_dir);
    (void)snprintf(p_ch3,   sizeof(p_ch3),   "%s/c3.ikc", tmp_dir);
    (void)snprintf(p_cover, sizeof(p_cover), "%s/in_cover.pgm", tmp_dir);
    (void)snprintf(p_book,  sizeof(p_book),  "%s/packed.ikb", tmp_dir);
    (void)snprintf(p_split, sizeof(p_split), "%s/split_out", tmp_dir);
    (void)snprintf(p_ext,   sizeof(p_ext),   "%s/ext_out", tmp_dir);

    CHECK(ikb_atomic_write_buf(p_ch0, g_min.data, g_min.size) == IKB_OK);
    CHECK(ikb_atomic_write_buf(p_ch1, g_rich.data, g_rich.size) == IKB_OK);
    CHECK(ikb_atomic_write_buf(p_ch3, g_verb.data, g_verb.size) == IKB_OK);

    const char *pgm_hdr = "P5\n8 8\n255\n";
    uint8_t pgm_file[64 + 64];
    size_t ph_len = strlen(pgm_hdr);
    memcpy(pgm_file, pgm_hdr, ph_len);
    for (uint32_t i = 0u; i < 64u; i++) pgm_file[ph_len + i] = (uint8_t)((i & 0x0Fu) * 17u);
    CHECK(ikb_atomic_write_buf(p_cover, pgm_file, ph_len + 64u) == IKB_OK);

#if defined(IKB_INSPECT_BIN) && defined(IKB_MERGE_BIN)
    /* SOURCE_DATE_EPOCH takes precedence over --timestamp (§5.3) */
    CHECK(setenv("SOURCE_DATE_EPOCH", "1700000000", 1) == 0);
    char *pack_argv[] = {
        (char *)IKB_MERGE_BIN,
        (char *)"--pack",
        (char *)"--out", p_book,
        (char *)"--title", (char *)"CLI 打包测试",
        (char *)"--author", (char *)"作者一",
        (char *)"--author", (char *)"作者二",
        (char *)"--lang", (char *)"zh-CN",
        (char *)"--book-id", (char *)"cli-test-001",
        (char *)"--timestamp", (char *)"999999",
        (char *)"--cover", p_cover,
        (char *)"--chapter", p_ch0, (char *)"--chapter-title", (char *)"第一章",
        (char *)"--chapter", p_ch1, (char *)"--chapter-title", (char *)"第二章",
        (char *)"--missing", (char *)"103:2048", (char *)"--chapter-title", (char *)"缺章",
        (char *)"--chapter", p_ch3, (char *)"--chapter-title", (char *)"第四章",
        (char *)"--verify-all",
        NULL
    };
    CHECK(run_cmd_argv(pack_argv) == 0);
    (void)unsetenv("SOURCE_DATE_EPOCH");

    /* Verify packed book & extract */
    char *verify_argv[] = { (char *)IKB_INSPECT_BIN, p_book, (char *)"--verify", (char *)"--extract", p_ext, NULL };
    CHECK(run_cmd_argv(verify_argv) == 0);

    char ext_cover[600], ext_img[600], ext_summary[600];
    (void)snprintf(ext_cover,   sizeof(ext_cover),   "%s/cover.pgm", p_ext);
    (void)snprintf(ext_img,     sizeof(ext_img),     "%s/ch_0001_uid102_img_0001.pgm", p_ext);
    (void)snprintf(ext_summary, sizeof(ext_summary), "%s/summary.txt", p_ext);
    CHECK(file_exists(ext_cover));
    CHECK(file_exists(ext_img));
    CHECK(file_exists(ext_summary));

    size_t sum_len = 0u;
    char *sum_txt = (char *)read_disk_file(ext_summary, &sum_len);
    CHECK(sum_txt != NULL);
    /* Verify SOURCE_DATE_EPOCH=1700000000 won over --timestamp 999999 */
    CHECK(strstr(sum_txt, "meta.CREATED_AT=1700000000") != NULL);
    free(sum_txt);

    /* Split book and verify 100% byte-for-byte zero-transcode identity! */
    char *split_argv[] = { (char *)IKB_MERGE_BIN, (char *)"--split", p_book, (char *)"--out-dir", p_split, NULL };
    CHECK(run_cmd_argv(split_argv) == 0);

    const struct { uint32_t uid; const ikb_grow_io_t *orig; } check_split[3] = {
        { 101u, &g_min  },
        { 102u, &g_rich },
        { 104u, &g_verb }
    };
    for (size_t i = 0u; i < 3u; i++) {
        char sp_path[600];
        (void)snprintf(sp_path, sizeof(sp_path), "%s/%u.ikc", p_split, check_split[i].uid);
        size_t slen = 0u;
        uint8_t *sbytes = read_disk_file(sp_path, &slen);
        CHECK(sbytes != NULL);
        CHECK(slen == check_split[i].orig->size);
        CHECK(memcmp(sbytes, check_split[i].orig->data, slen) == 0);
        free(sbytes);
    }
#endif

    /* §6.3 Startup Recovery test:
     *   1. rollback.ikc.bak (without rollback.ikc) -> rolled back to rollback.ikc
     *   2. clean.ikc + clean.ikc.bak -> clean.ikc.bak removed, clean.ikc kept
     *   3. pub.ikc.tmp (valid IKC1, no pub.ikc) -> published to pub.ikc
     *   4. bad.ikc.tmp (corrupt/truncated, no bad.ikc) -> removed
     *   5. progress.wrp.bak & progress.wrp + notes.wrt.bak (non-inkbook!) -> UNTOUCHED! */
    char rec_dir[512];
    (void)snprintf(rec_dir, sizeof(rec_dir), "%s/recover", tmp_dir);
    CHECK(mkdir(rec_dir, 0755) == 0);

    char f_rb_bak[600], f_rb_dst[600];
    char f_cl_base[600], f_cl_bak[600];
    char f_pub_tmp[600], f_pub_dst[600];
    char f_bad_tmp[600], f_bad_dst[600];
    char f_wrp_base[600], f_wrp_bak[600], f_wrt_bak[600];

    (void)snprintf(f_rb_bak,   sizeof(f_rb_bak),   "%s/rollback.ikc.bak", rec_dir);
    (void)snprintf(f_rb_dst,   sizeof(f_rb_dst),   "%s/rollback.ikc", rec_dir);
    (void)snprintf(f_cl_base,  sizeof(f_cl_base),  "%s/clean.ikc", rec_dir);
    (void)snprintf(f_cl_bak,   sizeof(f_cl_bak),   "%s/clean.ikc.bak", rec_dir);
    (void)snprintf(f_pub_tmp,  sizeof(f_pub_tmp),  "%s/pub.ikc.tmp", rec_dir);
    (void)snprintf(f_pub_dst,  sizeof(f_pub_dst),  "%s/pub.ikc", rec_dir);
    (void)snprintf(f_bad_tmp,  sizeof(f_bad_tmp),  "%s/bad.ikc.tmp", rec_dir);
    (void)snprintf(f_bad_dst,  sizeof(f_bad_dst),  "%s/bad.ikc", rec_dir);
    (void)snprintf(f_wrp_base, sizeof(f_wrp_base), "%s/progress.wrp", rec_dir);
    (void)snprintf(f_wrp_bak,  sizeof(f_wrp_bak),  "%s/progress.wrp.bak", rec_dir);
    (void)snprintf(f_wrt_bak,  sizeof(f_wrt_bak),  "%s/105t.wrt.bak", rec_dir);

    CHECK(ikb_atomic_write_buf(f_rb_bak,   g_min.data, g_min.size) == IKB_OK);
    CHECK(ikb_atomic_write_buf(f_cl_base,  g_min.data, g_min.size) == IKB_OK);
    CHECK(ikb_atomic_write_buf(f_cl_bak,   g_min.data, g_min.size) == IKB_OK);
    CHECK(ikb_atomic_write_buf(f_pub_tmp,  g_min.data, g_min.size) == IKB_OK);
    CHECK(ikb_atomic_write_buf(f_bad_tmp,  g_min.data, 20u /* truncated */) == IKB_OK);
    CHECK(ikb_atomic_write_buf(f_wrp_base, "cur_prog", 8u) == IKB_OK);
    CHECK(ikb_atomic_write_buf(f_wrp_bak,  "bak_prog", 8u) == IKB_OK);
    CHECK(ikb_atomic_write_buf(f_wrt_bak,  "wrt_bak!", 8u) == IKB_OK);

    ikb_recover_stats_t rstats;
    CHECK(ikb_recover_dir(rec_dir, &rstats) == IKB_OK);
    CHECK(rstats.bak_rolled_back == 1u);
    CHECK(rstats.bak_cleaned     == 1u);
    CHECK(rstats.tmp_published   == 1u);
    CHECK(rstats.tmp_removed     == 1u);

    CHECK(file_exists(f_rb_dst)  && !file_exists(f_rb_bak));
    CHECK(file_exists(f_cl_base) && !file_exists(f_cl_bak));
    CHECK(file_exists(f_pub_dst) && !file_exists(f_pub_tmp));
    CHECK(!file_exists(f_bad_dst) && !file_exists(f_bad_tmp));
    /* Non-inkbook .bak files MUST still exist intact! */
    CHECK(file_exists(f_wrp_base) && file_exists(f_wrp_bak) && file_exists(f_wrt_bak));

    /* Clean up temporary directory */
    char rm_cmd[600];
    (void)snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf '%s'", tmp_dir);
    (void)system(rm_cmd);

    ikb_grow_io_free(&g_min);
    ikb_grow_io_free(&g_rich);
    ikb_grow_io_free(&g_verb);
}

/* -------------------------------------------------------------------------
 * Test 6: Exhaustive negative, tamper, CRC, compat/incompat, and mirror tests
 * ------------------------------------------------------------------------- */
static void test_negative_and_tamper_cases(void) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_grow_io_t g_min, g_rich, g_verb, g_book;
    CHECK(build_golden_minimal_ikc(&g_min));
    CHECK(build_golden_rich_ikc(&g_rich));
    CHECK(build_golden_verbatim_ikc(&g_verb));
    CHECK(build_golden_sample_book(&g_min, &g_rich, &g_verb, &g_book));

    /* --- A. IKC1 CRC tamper, compat vs incompat flags, non-zero reserved, non-zero pad --- */
    {
        uint8_t *buf = (uint8_t *)malloc(g_rich.size);
        CHECK(buf != NULL);

        /* 1. Header CRC tamper -> IKB_ERR_CRC */
        memcpy(buf, g_rich.data, g_rich.size);
        buf[0x08] ^= 0x01u;
        ikb_mem_io_t mio; ikb_io_t io; ikc_reader_t cr;
        ikb_mem_io_init_ro(&mio, buf, g_rich.size, &io);
        CHECK(ikc_open(&cr, &io, NULL) == IKB_ERR_CRC);

        /* 2. meta_text_crc32 tamper -> IKB_ERR_CRC */
        memcpy(buf, g_rich.data, g_rich.size);
        buf[0x44] ^= 0x80u;
        ikb_mem_io_init_ro(&mio, buf, g_rich.size, &io);
        CHECK(ikc_open(&cr, &io, NULL) == IKB_OK);
        void *owner = NULL; ikc_chapter_view_t view;
        CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_ERR_CRC);

        /* 3. Image blob CRC tamper -> IKB_ERR_CRC */
        memcpy(buf, g_rich.data, g_rich.size);
        buf[g_rich.size - 4u] ^= 0x40u; /* inside last image blob */
        ikb_mem_io_init_ro(&mio, buf, g_rich.size, &io);
        CHECK(ikc_open(&cr, &io, NULL) == IKB_OK);
        CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_OK);
        ikb_image_info_t img1;
        CHECK(ikc_view_image(&view, 1u, &img1, NULL) == IKB_OK);
        uint8_t pix[17 * 12];
        CHECK(ikc_decode_image(&cr, &img1, alloc, IKB_PIX_L8, IKB_DITHER_NONE, pix, sizeof(pix)) == IKB_ERR_CRC);
        alloc->free(alloc->ctx, owner);

        /* 4. Unsupported version (version = 2) -> IKB_ERR_UNSUPPORTED */
        memcpy(buf, g_rich.data, g_rich.size);
        put_u16_le(buf + 0x04u, 2u);
        reseal_ikc_hdr_crc(buf);
        ikb_mem_io_init_ro(&mio, buf, g_rich.size, &io);
        CHECK(ikc_open(&cr, &io, NULL) == IKB_ERR_UNSUPPORTED);

        /* 5. Unknown incompat flag bit (0x0100) -> IKB_ERR_UNSUPPORTED */
        memcpy(buf, g_rich.data, g_rich.size);
        put_u16_le(buf + 0x06u, (uint16_t)(cr.hdr.flags | 0x0100u));
        reseal_ikc_hdr_crc(buf);
        ikb_mem_io_init_ro(&mio, buf, g_rich.size, &io);
        CHECK(ikc_open(&cr, &io, NULL) == IKB_ERR_UNSUPPORTED);

        /* 6. Unknown compat flag bits (0x00C0) + non-zero reserved0/reserved1 -> MUST BE ACCEPTED (§6.2)! */
        memcpy(buf, g_rich.data, g_rich.size);
        uint16_t orig_flags = (uint16_t)(buf[0x06] | ((uint16_t)buf[0x07] << 8));
        put_u16_le(buf + 0x06u, (uint16_t)(orig_flags | 0x00C0u));
        buf[0x21u] = 0xFEu;             /* reserved0 */
        put_u16_le(buf + 0x26u, 0xBEEFu); /* reserved1 */
        reseal_ikc_hdr_crc(buf);
        ikb_mem_io_init_ro(&mio, buf, g_rich.size, &io);
        CHECK(ikc_open(&cr, &io, NULL) == IKB_OK);
        CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_OK);
        alloc->free(alloc->ctx, owner);

        /* 7. Non-zero alignment pad byte in StringPool pad (recomputing meta_text_crc32!) -> IKB_ERR_FORMAT */
        memcpy(buf, g_rich.data, g_rich.size);
        uint32_t sp_off = get_u32_le(buf + 0x2Cu);
        uint32_t sp_sz  = get_u32_le(buf + 0x30u);
        uint32_t tx_off = get_u32_le(buf + 0x14u);
        uint32_t mt_sz  = get_u32_le(buf + 0x10u);
        if (sp_off + sp_sz < tx_off) {
            buf[sp_off + sp_sz] = 0xFFu;
            uint32_t new_mt_crc = ikb_crc32(buf + 0x40u, mt_sz - 0x40u);
            put_u32_le(buf + 0x3Cu, new_mt_crc);
            reseal_ikc_hdr_crc(buf);
            ikb_mem_io_init_ro(&mio, buf, g_rich.size, &io);
            CHECK(ikc_open(&cr, &io, NULL) == IKB_OK);
            CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_ERR_FORMAT);
        }

        /* 8. Non-canonical text_offset shifted by +4 -> IKB_ERR_FORMAT */
        memcpy(buf, g_rich.data, g_rich.size);
        put_u32_le(buf + 0x14u, tx_off + 4u);
        reseal_ikc_hdr_crc(buf);
        ikb_mem_io_init_ro(&mio, buf, g_rich.size, &io);
        CHECK(ikc_open(&cr, &io, NULL) == IKB_ERR_FORMAT);

        /* 9. Soft limits enforcement -> IKB_ERR_LIMIT */
        ikb_limits_t tight;
        ikb_limits_default(&tight);
        tight.max_spans = 5u;
        ikb_mem_io_init_ro(&mio, g_rich.data, g_rich.size, &io);
        CHECK(ikc_open(&cr, &io, &tight) == IKB_ERR_LIMIT);

        free(buf);
    }

    /* --- B. IKC1 Span / Text / Footnote semantic rejection tests --- */
    {
        /* Trailing '\n' in Text */
        ikc_build_meta_t m;
        memset(&m, 0, sizeof(m));
        m.text = "非法末尾换行\n";
        m.text_size = (uint32_t)strlen(m.text);
        ikb_grow_io_t g; ikb_io_t io;
        ikb_grow_io_init(&g, false, &io);
        CHECK(ikc_write(&io, &m, NULL, NULL, NULL, NULL) == IKB_ERR_FORMAT);
        ikb_grow_io_free(&g);

        /* '\t' outside CODE_BLOCK */
        m.text = "代码块外制表符\t非法";
        m.text_size = (uint32_t)strlen(m.text);
        ikb_grow_io_init(&g, false, &io);
        CHECK(ikc_write(&io, &m, NULL, NULL, NULL, NULL) == IKB_ERR_FORMAT);
        ikb_grow_io_free(&g);

        /* Inline span crossing '\n' */
        m.text = "第一段\n第二段";
        m.text_size = (uint32_t)strlen(m.text);
        ikb_span_t cross_nl = { 0u, m.text_size, IKB_SPAN_BOLD, 0u, 0u };
        m.spans = &cross_nl;
        m.span_count = 1u;
        ikb_grow_io_init(&g, false, &io);
        CHECK(ikc_write(&io, &m, NULL, NULL, NULL, NULL) == IKB_ERR_FORMAT);
        ikb_grow_io_free(&g);

        /* QUOTE skipping depth (arg=2 without outer arg=1) */
        ikb_span_t bad_q = { 0u, 9u, IKB_SPAN_QUOTE, 2u, 0u };
        m.spans = &bad_q;
        ikb_grow_io_init(&g, false, &io);
        CHECK(ikc_write(&io, &m, NULL, NULL, NULL, NULL) == IKB_ERR_FORMAT);
        ikb_grow_io_free(&g);

        /* Overlapping HEADING and CODE_BLOCK */
        ikb_span_t ov[2] = {
            { 0u, 9u, IKB_SPAN_HEADING,    1u, 0u },
            { 0u, 9u, IKB_SPAN_CODE_BLOCK, 0u, 0u }
        };
        m.spans = ov;
        m.span_count = 2u;
        ikb_grow_io_init(&g, false, &io);
        CHECK(ikc_write(&io, &m, NULL, NULL, NULL, NULL) == IKB_ERR_FORMAT);
        ikb_grow_io_free(&g);

        /* HR on non-empty paragraph */
        ikb_span_t bad_hr = { 0u, 0u, IKB_SPAN_HR, 0u, 0u };
        m.spans = &bad_hr;
        m.span_count = 1u;
        ikb_grow_io_init(&g, false, &io);
        CHECK(ikc_write(&io, &m, NULL, NULL, NULL, NULL) == IKB_ERR_FORMAT);
        ikb_grow_io_free(&g);

        /* Footnote containing '\n' */
        m.spans = NULL;
        m.span_count = 0u;
        ikc_footnote_input_t bad_fn = { 3u, "换行\n非法", 10u, 0u };
        m.footnotes = &bad_fn;
        m.footnote_count = 1u;
        ikb_grow_io_init(&g, false, &io);
        CHECK(ikc_write(&io, &m, NULL, NULL, NULL, NULL) == IKB_ERR_FORMAT);
        ikb_grow_io_free(&g);
    }

    /* --- C. IKB1 CRC tamper (all 5 CRCs), mirror mismatch, duplicate UID, compat/incompat --- */
    {
        uint8_t *buf = (uint8_t *)malloc(g_book.size);
        CHECK(buf != NULL);
        ikb_mem_io_t mio; ikb_io_t io; ikb_reader_t br;

        uint64_t meta_off  = get_u64_le(g_book.data + 0x18u);
        uint64_t cover_off = get_u64_le(g_book.data + 0x28u);
        uint64_t toc_off   = get_u64_le(g_book.data + 0x38u);
        uint64_t idx_off   = get_u64_le(g_book.data + 0x48u);
        uint32_t idx_sz    = get_u32_le(g_book.data + 0x50u);

        /* 1. Book Header CRC tamper */
        memcpy(buf, g_book.data, g_book.size);
        buf[0x08] ^= 0x01u;
        ikb_mem_io_init_ro(&mio, buf, g_book.size, &io);
        CHECK(ikb_open(&br, &io, NULL) == IKB_ERR_CRC);

        /* 2. Meta CRC tamper (both buffered & zero-heap streaming) */
        memcpy(buf, g_book.data, g_book.size);
        buf[meta_off] ^= 0x01u;
        ikb_mem_io_init_ro(&mio, buf, g_book.size, &io);
        CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
        CHECK(ikb_read_meta(&br, alloc, NULL, NULL) == IKB_ERR_CRC);
        CHECK(ikb_read_meta(&br, NULL,  NULL, NULL) == IKB_ERR_CRC);

        /* 3. Cover CRC tamper */
        memcpy(buf, g_book.data, g_book.size);
        buf[cover_off + 16u] ^= 0x01u;
        ikb_mem_io_init_ro(&mio, buf, g_book.size, &io);
        CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
        ikb_cover_hdr_t chdr;
        CHECK(ikb_read_cover(&br, &chdr, NULL, 0u) == IKB_ERR_CRC);

        /* 4. TOC CRC tamper (both buffered & zero-heap streaming) */
        memcpy(buf, g_book.data, g_book.size);
        buf[toc_off] ^= 0x01u;
        ikb_mem_io_init_ro(&mio, buf, g_book.size, &io);
        CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
        CHECK(ikb_read_toc(&br, alloc, NULL, NULL) == IKB_ERR_CRC);
        CHECK(ikb_read_toc(&br, NULL,  NULL, NULL) == IKB_ERR_CRC);

        /* 5. Index CRC tamper */
        memcpy(buf, g_book.data, g_book.size);
        buf[idx_off] ^= 0x01u;
        ikb_mem_io_init_ro(&mio, buf, g_book.size, &io);
        CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
        CHECK(ikb_verify_index(&br) == IKB_ERR_CRC);

        /* 6. Mirror mismatch on Chapter 0 text_raw_size (with resealed index_crc32 & header_crc32) */
        memcpy(buf, g_book.data, g_book.size);
        put_u32_le(buf + idx_off + 0x10u, 9999u);
        put_u32_le(buf + 0x54u, ikb_crc32(buf + idx_off, idx_sz));
        reseal_ikb_hdr_crc(buf);
        ikb_mem_io_init_ro(&mio, buf, g_book.size, &io);
        CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
        CHECK(ikb_verify_index(&br) == IKB_OK);
        ikc_reader_t cr;
        CHECK(ikb_open_chapter(&br, 0u, &cr) == IKB_ERR_FORMAT);

        /* 7. Duplicate chapter_uid on missing chapter 2 (set to 101 == ch 0):
         * ikb_verify_index (O(n) MCU open) passes; ikb_verify_index_uids rejects! */
        memcpy(buf, g_book.data, g_book.size);
        put_u32_le(buf + idx_off + 2u * 32u + 0x0Cu, 101u);
        put_u32_le(buf + 0x54u, ikb_crc32(buf + idx_off, idx_sz));
        reseal_ikb_hdr_crc(buf);
        ikb_mem_io_init_ro(&mio, buf, g_book.size, &io);
        CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
        CHECK(ikb_verify_index(&br) == IKB_OK);
        CHECK(ikb_verify_index_uids(&br, alloc) == IKB_ERR_FORMAT);

        /* 8. Unknown compat flag bits (0x00E0) + non-zero reserved u32 -> ACCEPTED (§6.2);
         * unknown incompat flag bit (0x0200) -> IKB_ERR_UNSUPPORTED! */
        memcpy(buf, g_book.data, g_book.size);
        uint16_t bflags = (uint16_t)(buf[0x06] | ((uint16_t)buf[0x07] << 8));
        put_u16_le(buf + 0x06u, (uint16_t)(bflags | 0x00E0u));
        put_u32_le(buf + 0x58u, 0xDEADBEEFu);
        reseal_ikb_hdr_crc(buf);
        ikb_mem_io_init_ro(&mio, buf, g_book.size, &io);
        CHECK(ikb_open(&br, &io, NULL) == IKB_OK);

        put_u16_le(buf + 0x06u, (uint16_t)(bflags | 0x0200u));
        reseal_ikb_hdr_crc(buf);
        ikb_mem_io_init_ro(&mio, buf, g_book.size, &io);
        CHECK(ikb_open(&br, &io, NULL) == IKB_ERR_UNSUPPORTED);

        free(buf);
    }

    ikb_grow_io_free(&g_min);
    ikb_grow_io_free(&g_rich);
    ikb_grow_io_free(&g_verb);
    ikb_grow_io_free(&g_book);
}

/* -------------------------------------------------------------------------
 * Test 7 & 8: 1,000-entry ikb_scan_index acceptance (integration-weread §6.5)
 *   - Separate instrumentation of index-region read_at calls (125 x 256 B)
 *     vs header, metadata, and chapter-open reads
 *   - Exact file-order visitation (0..999), missing-chapter placeholders
 *   - Fault injection: CRC mismatch, valid-CRC illegal entries, I/O error
 *   - Provisional callback staging discarded whenever scan returns != IKB_OK
 *   - Independent single-entry ikb_find_chapter_by_uid on same 1,000-ch book
 * ------------------------------------------------------------------------- */
#define IKB_TEST_1000_CHAPTERS 1000u

typedef struct {
    ikb_io_t  base;
    uint64_t  meta_start;
    uint64_t  meta_end;
    uint64_t  index_start;
    uint64_t  index_end;
    uint64_t  chapters_start;

    uint32_t  total_reads;
    uint32_t  header_reads;
    uint32_t  meta_reads;
    uint32_t  index_reads;
    uint32_t  chapter_reads;
    uint32_t  other_reads;

    bool      track_index_seq;
    bool      index_seq_ok;
    uint64_t  expected_next_index_off;
    uint64_t  index_bytes_read;
    size_t    min_index_read_len;
    size_t    max_index_read_len;

    uint32_t  fail_on_index_read; /* 1-based index_reads trigger; 0 = disabled */
    ikb_err_t fail_err;
} counted_io_t;

static bool test_ranges_overlap_u64(uint64_t a_start, uint64_t a_end, uint64_t b_start, uint64_t b_end) {
    return a_start < b_end && b_start < a_end;
}

static ikb_err_t counted_io_read_at(void *ctx_ptr, uint64_t offset, void *buf, size_t n) {
    counted_io_t *cio = (counted_io_t *)ctx_ptr;
    uint64_t read_end = (n <= (size_t)(UINT64_MAX - offset)) ? (offset + (uint64_t)n) : UINT64_MAX;
    cio->total_reads++;

    if (cio->index_end > cio->index_start
        && test_ranges_overlap_u64(offset, read_end, cio->index_start, cio->index_end)) {
        cio->index_reads++;
        if (offset < cio->index_start || read_end > cio->index_end) {
            cio->other_reads++;
            cio->index_seq_ok = false;
        }
        if (cio->fail_on_index_read > 0u && cio->index_reads == cio->fail_on_index_read) {
            return cio->fail_err;
        }
        if (cio->track_index_seq) {
            if (offset != cio->expected_next_index_off) {
                cio->index_seq_ok = false;
            }
            cio->expected_next_index_off = read_end;
            cio->index_bytes_read += (uint64_t)n;
            if (n > cio->max_index_read_len) {
                cio->max_index_read_len = n;
            }
            if (cio->min_index_read_len == 0u || n < cio->min_index_read_len) {
                cio->min_index_read_len = n;
            }
        }
    } else if (test_ranges_overlap_u64(offset, read_end, 0ull, (uint64_t)IKB_HEADER_SIZE)) {
        cio->header_reads++;
    } else if (cio->meta_end > cio->meta_start
               && test_ranges_overlap_u64(offset, read_end, cio->meta_start, cio->meta_end)) {
        cio->meta_reads++;
    } else if (cio->chapters_start > 0ull && offset >= cio->chapters_start) {
        cio->chapter_reads++;
    } else {
        cio->other_reads++;
    }

    return cio->base.read_at(cio->base.ctx, offset, buf, n);
}

static ikb_err_t counted_io_get_size(void *ctx_ptr, uint64_t *out_size) {
    counted_io_t *cio = (counted_io_t *)ctx_ptr;
    return cio->base.get_size(cio->base.ctx, out_size);
}

static void counted_io_init(counted_io_t *cio, const ikb_io_t *base_io, ikb_io_t *out_io) {
    memset(cio, 0, sizeof(*cio));
    cio->base         = *base_io;
    cio->index_seq_ok = true;
    out_io->read_at   = counted_io_read_at;
    out_io->write_at  = NULL;
    out_io->get_size  = counted_io_get_size;
    out_io->sync      = NULL;
    out_io->ctx       = cio;
}

static void counted_io_set_sections(counted_io_t *cio, const ikb_header_t *hdr) {
    cio->meta_start     = hdr->meta_offset;
    cio->meta_end       = hdr->meta_offset + (uint64_t)hdr->meta_size;
    cio->index_start    = hdr->index_offset;
    cio->index_end      = hdr->index_offset + (uint64_t)hdr->index_size;
    cio->chapters_start = cio->index_end;
}

static void counted_io_reset_index_seq(counted_io_t *cio, uint64_t start_off, bool enable_seq) {
    cio->index_reads             = 0u;
    cio->index_bytes_read        = 0ull;
    cio->min_index_read_len      = 0u;
    cio->max_index_read_len      = 0u;
    cio->track_index_seq         = enable_seq;
    cio->index_seq_ok            = true;
    cio->expected_next_index_off = start_off;
}

typedef struct {
    ikb_chapter_entry_t *staged;
    ikb_chapter_entry_t *published;
    uint32_t             capacity;
    uint32_t             staged_count;
    uint32_t             callbacks_seen;
    uint32_t             published_count;
    bool                 order_ok;
    bool                 published_valid;
} scan_collector_t;

static void scan_collector_visit(uint32_t entry_idx, const ikb_chapter_entry_t *entry, void *ctx_ptr) {
    scan_collector_t *st = (scan_collector_t *)ctx_ptr;
    st->callbacks_seen++;
    if (entry_idx != st->staged_count || entry_idx >= st->capacity) {
        st->order_ok = false;
        return;
    }
    st->staged[st->staged_count++] = *entry;
}

/* Models a real caller that stages callbacks provisionally and ONLY publishes
 * when ikb_scan_index() completes with IKB_OK; on any error, provisional entries
 * are discarded and previously published state (if any) remains untouched. */
static ikb_err_t scan_and_publish(const ikb_reader_t *br, scan_collector_t *st) {
    st->staged_count   = 0u;
    st->callbacks_seen = 0u;
    st->order_ok       = true;

    ikb_err_t err = ikb_scan_index(br, scan_collector_visit, st);
    if (err != IKB_OK) {
        memset(st->staged, 0, (size_t)st->capacity * sizeof(ikb_chapter_entry_t));
        st->staged_count = 0u;
        return err;
    }

    memcpy(st->published, st->staged, (size_t)st->staged_count * sizeof(ikb_chapter_entry_t));
    st->published_count = st->staged_count;
    st->published_valid = true;
    return IKB_OK;
}

static bool chapter_entry_equal(const ikb_chapter_entry_t *a, const ikb_chapter_entry_t *b) {
    return a->offset == b->offset
        && a->size == b->size
        && a->chapter_uid == b->chapter_uid
        && a->text_raw_size == b->text_raw_size
        && a->char_count_utf16 == b->char_count_utf16
        && a->image_count == b->image_count
        && a->flags == b->flags
        && a->meta_text_crc32 == b->meta_text_crc32;
}

static bool build_thousand_chapter_book(ikb_grow_io_t *out_book,
                                        ikb_chapter_entry_t *out_expected) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();

    uint8_t meta_tlv[256];
    size_t meta_len = 0u;
    const char *title = "千章索引顺序扫描验收测试书";
    const char *bid   = "ikb-index-1000-fixture";
    if (ikb_meta_append_str(meta_tlv, sizeof(meta_tlv), &meta_len, IKB_META_TITLE, title, strlen(title)) != IKB_OK
        || ikb_meta_append_str(meta_tlv, sizeof(meta_tlv), &meta_len, IKB_META_BOOK_ID, bid, strlen(bid)) != IKB_OK) {
        return false;
    }

    ikb_book_meta_buf_t mbuf = { meta_tlv, (uint32_t)meta_len, 0u };
    ikb_io_t dst;
    ikb_grow_io_init(out_book, true /* write-only */, &dst);

    ikb_merger_t m;
    if (ikb_merge_begin(&m, &dst, &mbuf, NULL, NULL, 0u, IKB_TEST_1000_CHAPTERS, alloc) != IKB_OK) {
        ikb_grow_io_free(out_book);
        return false;
    }

    static const uint8_t k_img_2x2[4] = { 0x10u, 0x40u, 0x90u, 0xE0u };
    test_blob_emit_ctx_t img_ctx;
    memset(&img_ctx, 0, sizeof(img_ctx));
    img_ctx.blobs[0] = k_img_2x2;
    img_ctx.lens[0]  = sizeof(k_img_2x2);

    uint8_t ch_buf[512];
    for (uint32_t i = 0u; i < IKB_TEST_1000_CHAPTERS; i++) {
        /* Distinct, non-monotonic UIDs to verify exact file order rather than UID order */
        uint32_t uid = ((i & 1u) == 0u) ? (50000u + i) : (20000u - i);
        bool is_missing = ((i % 4u) == 1u);

        if (is_missing) {
            uint32_t exp_raw = (i == 1u) ? 0u : (1024u + i * 16u);
            if (ikb_merge_add_missing(&m, uid, exp_raw) != IKB_OK) {
                ikb_merge_abort(&m);
                ikb_grow_io_free(out_book);
                return false;
            }
            memset(&out_expected[i], 0, sizeof(out_expected[i]));
            out_expected[i].chapter_uid   = uid;
            out_expected[i].text_raw_size = exp_raw;
            continue;
        }

        char ch_text[128];
        int tlen = 0;
        bool has_img = (i == 400u);
        if (has_img) {
            tlen = snprintf(ch_text, sizeof(ch_text), "Chapter %u uid=%u\n\xEF\xBF\xBC", i, uid);
        } else {
            tlen = snprintf(ch_text, sizeof(ch_text), "Chapter %u uid=%u pad_%0*u",
                            i, uid, (int)((i % 7u) + 1u), i);
        }
        if (tlen <= 0 || (size_t)tlen >= sizeof(ch_text)) {
            ikb_merge_abort(&m);
            ikb_grow_io_free(out_book);
            return false;
        }

        ikc_image_input_t img_in;
        memset(&img_in, 0, sizeof(img_in));
        if (has_img) {
            img_in.text_offset = (uint32_t)tlen - 3u;
            img_in.orig_w      = 2u;
            img_in.orig_h      = 2u;
            img_in.enc_w       = 2u;
            img_in.enc_h       = 2u;
            img_in.stride      = 2u;
            img_in.pixel_fmt   = IKB_PIX_L8;
            img_in.codec       = IKB_CODEC_RAW;
            img_in.raw_size    = sizeof(k_img_2x2);
        }

        ikc_build_meta_t cmeta;
        memset(&cmeta, 0, sizeof(cmeta));
        cmeta.chapter_uid   = uid;
        cmeta.flags         = ((i % 8u) == 0u) ? IKC_FLAG_TEXT_VERBATIM : 0u;
        cmeta.text_codec    = IKB_CODEC_RAW;
        cmeta.compute_utf16 = true;
        cmeta.text          = ch_text;
        cmeta.text_size     = (uint32_t)tlen;
        if (has_img) {
            cmeta.images      = &img_in;
            cmeta.image_count = 1u;
        }

        ikb_mem_io_t ch_mem;
        ikb_io_t ch_io;
        ikb_mem_io_init_rw(&ch_mem, ch_buf, 0u, sizeof(ch_buf), &ch_io);

        ikc_header_t chdr;
        if (ikc_write(&ch_io, &cmeta, has_img ? test_emit_image_cb : NULL,
                      has_img ? &img_ctx : NULL, NULL, &chdr) != IKB_OK) {
            ikb_merge_abort(&m);
            ikb_grow_io_free(out_book);
            return false;
        }

        uint64_t expected_off = m.write_offset;
        if (ikb_merge_add_ikc(&m, &ch_io, true) != IKB_OK) {
            ikb_merge_abort(&m);
            ikb_grow_io_free(out_book);
            return false;
        }

        out_expected[i].offset           = expected_off;
        out_expected[i].size             = chdr.total_size;
        out_expected[i].chapter_uid      = chdr.chapter_uid;
        out_expected[i].text_raw_size    = chdr.text_raw_size;
        out_expected[i].char_count_utf16 = chdr.char_count_utf16;
        out_expected[i].image_count      = chdr.image_count;
        out_expected[i].flags            = chdr.flags;
        out_expected[i].meta_text_crc32  = chdr.meta_text_crc32;
    }

    if (ikb_merge_finish(&m) != IKB_OK) {
        ikb_merge_abort(&m);
        ikb_grow_io_free(out_book);
        return false;
    }
    return true;
}

static bool verify_fixture_meta_cb(uint16_t tag, const uint8_t *val, uint16_t slice_len,
                                   uint16_t total_len, bool truncated, void *ctx_ptr) {
    (void)val;
    (void)slice_len;
    (void)total_len;
    (void)truncated;
    uint32_t *seen_mask = (uint32_t *)ctx_ptr;
    if (tag == IKB_META_TITLE) {
        *seen_mask |= 1u;
    } else if (tag == IKB_META_BOOK_ID) {
        *seen_mask |= 2u;
    }
    return true;
}

static void test_ikb_scan_index_1000_entries_and_uid_lookup(void) {
    ikb_chapter_entry_t *expected = (ikb_chapter_entry_t *)calloc(IKB_TEST_1000_CHAPTERS, sizeof(*expected));
    ikb_chapter_entry_t *staged   = (ikb_chapter_entry_t *)calloc(IKB_TEST_1000_CHAPTERS, sizeof(*staged));
    ikb_chapter_entry_t *published = (ikb_chapter_entry_t *)calloc(IKB_TEST_1000_CHAPTERS, sizeof(*published));
    CHECK(expected != NULL && staged != NULL && published != NULL);

    ikb_grow_io_t g_book;
    CHECK(build_thousand_chapter_book(&g_book, expected));

    ikb_mem_io_t mem_io;
    ikb_io_t base_io, wrapped_io;
    ikb_mem_io_init_ro(&mem_io, g_book.data, g_book.size, &base_io);

    counted_io_t cio;
    counted_io_init(&cio, &base_io, &wrapped_io);

    /* 1. Header open read is counted separately from index/meta/chapter reads */
    ikb_reader_t br;
    CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
    CHECK(br.hdr.chapter_count == IKB_TEST_1000_CHAPTERS);
    CHECK(br.hdr.index_size == IKB_TEST_1000_CHAPTERS * IKB_INDEX_ENTRY_SIZE);
    CHECK((br.hdr.flags & IKB_FLAG_HAS_MISSING_CHAPTERS) != 0u);
    CHECK(cio.header_reads == 1u && cio.meta_reads == 0u && cio.index_reads == 0u
          && cio.chapter_reads == 0u && cio.other_reads == 0u);

    counted_io_set_sections(&cio, &br.hdr);

    /* 2. Metadata reads are counted separately and touch 0 index bytes */
    uint32_t meta_mask = 0u;
    CHECK(ikb_read_meta(&br, NULL, verify_fixture_meta_cb, &meta_mask) == IKB_OK);
    CHECK(meta_mask == 3u);
    CHECK(cio.meta_reads > 0u && cio.index_reads == 0u && cio.chapter_reads == 0u
          && cio.header_reads == 1u && cio.other_reads == 0u);

    /* 3. Sequential batched ikb_scan_index over 1,000 entries (32,000 B / 256 B = 125 reads) */
    uint32_t hdr_before  = cio.header_reads;
    uint32_t meta_before = cio.meta_reads;
    uint32_t ch_before   = cio.chapter_reads;
    counted_io_reset_index_seq(&cio, br.hdr.index_offset, true);

    scan_collector_t collector;
    memset(&collector, 0, sizeof(collector));
    collector.staged    = staged;
    collector.published = published;
    collector.capacity  = IKB_TEST_1000_CHAPTERS;

    CHECK(scan_and_publish(&br, &collector) == IKB_OK);

    /* Exact read count and sequentiality assertions */
    CHECK(cio.index_reads == 125u);
    CHECK(cio.index_bytes_read == 32000ull);
    CHECK(cio.index_seq_ok);
    CHECK(cio.expected_next_index_off == br.hdr.index_offset + (uint64_t)br.hdr.index_size);
    CHECK(cio.min_index_read_len == 256u && cio.max_index_read_len == 256u);
    CHECK(cio.header_reads == hdr_before);
    CHECK(cio.meta_reads == meta_before);
    CHECK(cio.chapter_reads == ch_before);
    CHECK(cio.other_reads == 0u);

    /* Exact visitation order (0..999), field match, and missing-chapter placeholders */
    CHECK(collector.order_ok);
    CHECK(collector.callbacks_seen == IKB_TEST_1000_CHAPTERS);
    CHECK(collector.published_valid && collector.published_count == IKB_TEST_1000_CHAPTERS);

    uint32_t missing_cnt = 0u;
    uint32_t present_cnt = 0u;
    for (uint32_t i = 0u; i < IKB_TEST_1000_CHAPTERS; i++) {
        bool expect_missing = ((i % 4u) == 1u);
        CHECK(chapter_entry_equal(&collector.published[i], &expected[i]));
        CHECK(ikb_chapter_entry_is_missing(&collector.published[i]) == expect_missing);
        if (expect_missing) {
            CHECK(collector.published[i].offset == 0ull && collector.published[i].size == 0u);
            CHECK(collector.published[i].image_count == 0u && collector.published[i].flags == 0u
                  && collector.published[i].meta_text_crc32 == 0u);
            missing_cnt++;
        } else {
            CHECK(collector.published[i].offset >= br.hdr.index_offset + (uint64_t)br.hdr.index_size);
            CHECK(collector.published[i].size >= IKC_HEADER_SIZE);
            present_cnt++;
        }
    }
    CHECK(missing_cnt == 250u && present_cnt == 750u);

    /* 4. Chapter-open reads are counted separately from the 125-read index scan */
    cio.track_index_seq = false;
    uint32_t scan_index_reads = cio.index_reads;
    ikc_reader_t ch_open;
    CHECK(ikb_open_chapter(&br, 0u, &ch_open) == IKB_OK && ch_open.hdr.chapter_uid == expected[0].chapter_uid);
    CHECK(ikb_open_chapter(&br, 400u, &ch_open) == IKB_OK && ch_open.hdr.image_count == 1u);
    CHECK(ikb_open_chapter(&br, 999u, &ch_open) == IKB_OK && ch_open.hdr.chapter_uid == expected[999].chapter_uid);
    CHECK(ikb_open_chapter(&br, 1u, &ch_open) == IKB_ERR_NOT_FOUND);
    CHECK(cio.chapter_reads == 3u);
    CHECK(cio.index_reads == scan_index_reads + 4u);
    CHECK(cio.other_reads == 0u);

    printf("    ikb_scan_index(1000 entries): index_reads=%u, index_bytes=%llu, missing=%u, present=%u "
           "(separate header=%u, meta=%u, chapter_open=%u)\n",
           scan_index_reads, (unsigned long long)cio.index_bytes_read,
           missing_cnt, present_cnt, cio.header_reads, cio.meta_reads, cio.chapter_reads);

    /* 5. Single-entry ikb_find_chapter_by_uid works independently on a freshly opened reader */
    counted_io_t find_cio;
    ikb_io_t find_io;
    counted_io_init(&find_cio, &base_io, &find_io);

    ikb_reader_t find_br;
    CHECK(ikb_open(&find_br, &find_io, NULL) == IKB_OK);
    counted_io_set_sections(&find_cio, &find_br.hdr);

    uint32_t found_idx = UINT32_MAX;
    ikb_chapter_entry_t found_ce;

    /* First entry (batch 1) */
    counted_io_reset_index_seq(&find_cio, find_br.hdr.index_offset, false);
    CHECK(ikb_find_chapter_by_uid(&find_br, expected[0].chapter_uid, &found_idx, &found_ce) == IKB_OK);
    CHECK(found_idx == 0u && chapter_entry_equal(&found_ce, &expected[0])
          && !ikb_chapter_entry_is_missing(&found_ce));
    CHECK(find_cio.index_reads == 1u);

    /* Middle missing-chapter placeholder (index 501 -> batch 63) */
    counted_io_reset_index_seq(&find_cio, find_br.hdr.index_offset, false);
    CHECK(ikb_find_chapter_by_uid(&find_br, expected[501].chapter_uid, &found_idx, &found_ce) == IKB_OK);
    CHECK(found_idx == 501u && chapter_entry_equal(&found_ce, &expected[501])
          && ikb_chapter_entry_is_missing(&found_ce));
    CHECK(find_cio.index_reads == 63u);

    /* Last entry (index 999 -> batch 125) */
    counted_io_reset_index_seq(&find_cio, find_br.hdr.index_offset, false);
    CHECK(ikb_find_chapter_by_uid(&find_br, expected[999].chapter_uid, &found_idx, &found_ce) == IKB_OK);
    CHECK(found_idx == 999u && chapter_entry_equal(&found_ce, &expected[999])
          && !ikb_chapter_entry_is_missing(&found_ce));
    CHECK(find_cio.index_reads == 125u);

    /* Absent UID */
    counted_io_reset_index_seq(&find_cio, find_br.hdr.index_offset, false);
    CHECK(ikb_find_chapter_by_uid(&find_br, 0xDEAD0001u, &found_idx, &found_ce) == IKB_ERR_NOT_FOUND);
    CHECK(find_cio.index_reads == 125u);

    ikb_grow_io_free(&g_book);
    free(published);
    free(staged);
    free(expected);
}

static void reseal_ikb_index_and_hdr_crc(uint8_t *buf, uint64_t idx_off, uint32_t idx_sz) {
    put_u32_le(buf + 0x54u, ikb_crc32(buf + idx_off, (size_t)idx_sz));
    reseal_ikb_hdr_crc(buf);
}

static void test_ikb_scan_index_fault_injection(void) {
    ikb_chapter_entry_t *expected  = (ikb_chapter_entry_t *)calloc(IKB_TEST_1000_CHAPTERS, sizeof(*expected));
    ikb_chapter_entry_t *staged    = (ikb_chapter_entry_t *)calloc(IKB_TEST_1000_CHAPTERS, sizeof(*staged));
    ikb_chapter_entry_t *published = (ikb_chapter_entry_t *)calloc(IKB_TEST_1000_CHAPTERS, sizeof(*published));
    CHECK(expected != NULL && staged != NULL && published != NULL);

    ikb_grow_io_t g_book;
    CHECK(build_thousand_chapter_book(&g_book, expected));

    uint8_t *mut = (uint8_t *)malloc(g_book.size);
    CHECK(mut != NULL);

    uint64_t idx_off   = get_u64_le(g_book.data + 0x48u);
    uint32_t idx_sz    = get_u32_le(g_book.data + 0x50u);
    uint64_t file_size = get_u64_le(g_book.data + 0x10u);
    CHECK(idx_sz == IKB_TEST_1000_CHAPTERS * IKB_INDEX_ENTRY_SIZE);

    scan_collector_t col;
    memset(&col, 0, sizeof(col));
    col.staged    = staged;
    col.published = published;
    col.capacity  = IKB_TEST_1000_CHAPTERS;

    ikb_mem_io_t mio;
    ikb_io_t base_io, wrapped_io;
    counted_io_t cio;
    ikb_reader_t br;

    /* 1a. Flip a byte in last entry (UID) without fixing index_crc32 -> IKB_ERR_CRC.
     * All 1,000 callbacks fire before final CRC check, then provisional staging is discarded. */
    memcpy(mut, g_book.data, g_book.size);
    mut[idx_off + 999u * IKB_INDEX_ENTRY_SIZE + 0x0Cu] ^= 0x01u;
    ikb_mem_io_init_ro(&mio, mut, g_book.size, &base_io);
    counted_io_init(&cio, &base_io, &wrapped_io);
    CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
    counted_io_set_sections(&cio, &br.hdr);
    col.published_valid = false;
    col.published_count = 0u;
    CHECK(scan_and_publish(&br, &col) == IKB_ERR_CRC);
    CHECK(cio.index_reads == 125u);
    CHECK(col.callbacks_seen == 1000u);
    CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);

    /* 1b. Flip offset bit in entry #500 without fixing index_crc32 (breaks both format & CRC)
     * -> IKB_ERR_CRC MUST take precedence over IKB_ERR_FORMAT. */
    memcpy(mut, g_book.data, g_book.size);
    mut[idx_off + 500u * IKB_INDEX_ENTRY_SIZE + 0x00u] ^= 0x01u;
    ikb_mem_io_init_ro(&mio, mut, g_book.size, &base_io);
    counted_io_init(&cio, &base_io, &wrapped_io);
    CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
    counted_io_set_sections(&cio, &br.hdr);
    CHECK(scan_and_publish(&br, &col) == IKB_ERR_CRC);
    CHECK(cio.index_reads == 125u);
    CHECK(col.callbacks_seen == 500u);
    CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);

    /* 1c. Corrupt hdr.index_crc32 directly (with resealed header CRC) -> IKB_ERR_CRC. */
    memcpy(mut, g_book.data, g_book.size);
    mut[0x54u] ^= 0xFFu;
    reseal_ikb_hdr_crc(mut);
    ikb_mem_io_init_ro(&mio, mut, g_book.size, &base_io);
    counted_io_init(&cio, &base_io, &wrapped_io);
    CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
    counted_io_set_sections(&cio, &br.hdr);
    CHECK(scan_and_publish(&br, &col) == IKB_ERR_CRC);
    CHECK(cio.index_reads == 125u);
    CHECK(col.callbacks_seen == 1000u);
    CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);

    /* 2a. Valid CRC32, illegal entry: half-missing (offset == 0, size != 0) on missing entry #501 */
    memcpy(mut, g_book.data, g_book.size);
    put_u32_le(mut + idx_off + 501u * IKB_INDEX_ENTRY_SIZE + 0x08u, 64u);
    reseal_ikb_index_and_hdr_crc(mut, idx_off, idx_sz);
    ikb_mem_io_init_ro(&mio, mut, g_book.size, &base_io);
    counted_io_init(&cio, &base_io, &wrapped_io);
    CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
    counted_io_set_sections(&cio, &br.hdr);
    CHECK(scan_and_publish(&br, &col) == IKB_ERR_FORMAT);
    CHECK(cio.index_reads == 125u);
    CHECK(col.callbacks_seen == 501u);
    CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);

    /* 2b. Valid CRC32, illegal entry: non-zero flags on missing placeholder #501 */
    memcpy(mut, g_book.data, g_book.size);
    put_u16_le(mut + idx_off + 501u * IKB_INDEX_ENTRY_SIZE + 0x1Au, IKC_FLAG_TEXT_VERBATIM);
    reseal_ikb_index_and_hdr_crc(mut, idx_off, idx_sz);
    ikb_mem_io_init_ro(&mio, mut, g_book.size, &base_io);
    counted_io_init(&cio, &base_io, &wrapped_io);
    CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
    counted_io_set_sections(&cio, &br.hdr);
    CHECK(scan_and_publish(&br, &col) == IKB_ERR_FORMAT);
    CHECK(cio.index_reads == 125u);
    CHECK(col.callbacks_seen == 501u);
    CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);

    /* 2c. Valid CRC32, illegal entry: IKC_FLAG_HAS_IMAGES set on image_count == 0 entry #500 */
    memcpy(mut, g_book.data, g_book.size);
    put_u16_le(mut + idx_off + 500u * IKB_INDEX_ENTRY_SIZE + 0x1Au, IKC_FLAG_HAS_IMAGES);
    reseal_ikb_index_and_hdr_crc(mut, idx_off, idx_sz);
    ikb_mem_io_init_ro(&mio, mut, g_book.size, &base_io);
    counted_io_init(&cio, &base_io, &wrapped_io);
    CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
    counted_io_set_sections(&cio, &br.hdr);
    CHECK(scan_and_publish(&br, &col) == IKB_ERR_FORMAT);
    CHECK(cio.index_reads == 125u);
    CHECK(col.callbacks_seen == 500u);
    CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);

    /* 2d. Valid CRC32, illegal entry: out-of-bounds slice on entry #600 (offset + size > file_size) */
    memcpy(mut, g_book.data, g_book.size);
    put_u64_le(mut + idx_off + 600u * IKB_INDEX_ENTRY_SIZE + 0x00u, file_size - 32ull);
    reseal_ikb_index_and_hdr_crc(mut, idx_off, idx_sz);
    ikb_mem_io_init_ro(&mio, mut, g_book.size, &base_io);
    counted_io_init(&cio, &base_io, &wrapped_io);
    CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
    counted_io_set_sections(&cio, &br.hdr);
    CHECK(scan_and_publish(&br, &col) == IKB_ERR_FORMAT);
    CHECK(cio.index_reads == 125u);
    CHECK(col.callbacks_seen == 600u);
    CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);

    /* 2e. Valid CRC32, illegal entry: overlapping slice on entry #604 (offset < prev_end) */
    memcpy(mut, g_book.data, g_book.size);
    put_u64_le(mut + idx_off + 604u * IKB_INDEX_ENTRY_SIZE + 0x00u, expected[600].offset);
    reseal_ikb_index_and_hdr_crc(mut, idx_off, idx_sz);
    ikb_mem_io_init_ro(&mio, mut, g_book.size, &base_io);
    counted_io_init(&cio, &base_io, &wrapped_io);
    CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
    counted_io_set_sections(&cio, &br.hdr);
    CHECK(scan_and_publish(&br, &col) == IKB_ERR_FORMAT);
    CHECK(cio.index_reads == 125u);
    CHECK(col.callbacks_seen == 604u);
    CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);

    /* 2f. Valid CRC32, header IKB_FLAG_HAS_MISSING_CHAPTERS cleared despite missing entries */
    memcpy(mut, g_book.data, g_book.size);
    uint16_t hdr_flags = (uint16_t)(mut[0x06u] | ((uint16_t)mut[0x07u] << 8));
    put_u16_le(mut + 0x06u, (uint16_t)(hdr_flags & ~IKB_FLAG_HAS_MISSING_CHAPTERS));
    reseal_ikb_hdr_crc(mut);
    ikb_mem_io_init_ro(&mio, mut, g_book.size, &base_io);
    counted_io_init(&cio, &base_io, &wrapped_io);
    CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
    counted_io_set_sections(&cio, &br.hdr);
    CHECK(scan_and_publish(&br, &col) == IKB_ERR_FORMAT);
    CHECK(cio.index_reads == 125u);
    CHECK(col.callbacks_seen == 1u);
    CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);

    /* 3. Underlying read_at I/O failure partway through scan (batch #40 -> IKB_ERR_IO) */
    ikb_mem_io_init_ro(&mio, g_book.data, g_book.size, &base_io);
    counted_io_init(&cio, &base_io, &wrapped_io);
    CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
    counted_io_set_sections(&cio, &br.hdr);
    cio.fail_on_index_read = 40u;
    cio.fail_err           = IKB_ERR_IO;
    CHECK(scan_and_publish(&br, &col) == IKB_ERR_IO);
    CHECK(cio.index_reads == 40u);
    CHECK(col.callbacks_seen == 39u * 8u);
    CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);

    /* 4. Confirm previously published valid results survive a subsequent failed rescan */
    cio.fail_on_index_read = 0u;
    counted_io_reset_index_seq(&cio, br.hdr.index_offset, true);
    CHECK(scan_and_publish(&br, &col) == IKB_OK);
    CHECK(col.published_valid && col.published_count == IKB_TEST_1000_CHAPTERS);

    cio.fail_on_index_read = 40u;
    cio.fail_err           = IKB_ERR_IO;
    counted_io_reset_index_seq(&cio, br.hdr.index_offset, false);
    CHECK(scan_and_publish(&br, &col) == IKB_ERR_IO);
    CHECK(col.staged_count == 0u);
    CHECK(col.published_valid && col.published_count == IKB_TEST_1000_CHAPTERS);
    CHECK(chapter_entry_equal(&col.published[0], &expected[0]));
    CHECK(chapter_entry_equal(&col.published[501], &expected[501]));
    CHECK(chapter_entry_equal(&col.published[999], &expected[999]));

    free(mut);
    ikb_grow_io_free(&g_book);
    free(published);
    free(staged);
    free(expected);
}

/* -------------------------------------------------------------------------
 * Test 9: P2-1 standalone .ikc isolation against corrupt book.ikb
 *   (integration-weread §6.5 & §6.6 "本仓对 P2-1 的验证")
 *   - Valid standalone 101.ikc (normal chapter with UTF-16 count) and
 *     103.ikc (with IKC_FLAG_HAS_MISSING_IMAGES) alongside a multi-chapter
 *     book.ikb (10 chapters = 2 index batches of 8 + 2 entries).
 *   - Fault (a): Corrupt book.ikb header (bad magic -> IKB_ERR_FORMAT,
 *     bad header CRC -> IKB_ERR_CRC).
 *   - Fault (b): Corrupt book.ikb index CRC -> ikb_scan_index returns
 *     IKB_ERR_CRC and pre-CRC staged callbacks are NOT published.
 *   - Fault (c): Underlying read_at I/O error partway through ikb_scan_index
 *     (batch 2 after 8 batch-1 callbacks) -> returns IKB_ERR_IO and staged
 *     callbacks are NOT published.
 *   - Under all three faults, opening and loading standalone 101.ikc and
 *     103.ikc via ikc_open + ikc_load_meta_and_text still succeed identically.
 * ------------------------------------------------------------------------- */
typedef struct {
    const uint8_t *ikc_bytes;
    size_t         ikc_size;
    const char    *expected_text;
    uint32_t       expected_text_size;
    uint32_t       expected_uid;
    uint32_t       expected_utf16;
    uint16_t       expected_flags;
    uint16_t       expected_image_count;
    bool           expect_missing_img;
    const char    *expected_alt;
} standalone_ikc_expect_t;

static bool verify_standalone_ikc(const standalone_ikc_expect_t *exp) {
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_mem_io_t mio;
    ikb_io_t io;
    ikb_mem_io_init_ro(&mio, exp->ikc_bytes, exp->ikc_size, &io);

    ikc_reader_t cr;
    if (ikc_open(&cr, &io, NULL) != IKB_OK) {
        return false;
    }
    if (cr.hdr.chapter_uid != exp->expected_uid
        || cr.hdr.char_count_utf16 != exp->expected_utf16
        || cr.hdr.flags != exp->expected_flags
        || cr.hdr.text_raw_size != exp->expected_text_size
        || cr.hdr.image_count != exp->expected_image_count) {
        return false;
    }

    void *owner = NULL;
    ikc_chapter_view_t view;
    if (ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) != IKB_OK) {
        return false;
    }

    bool ok = (owner != NULL)
        && (view.chapter_uid == exp->expected_uid)
        && (view.char_count_utf16 == exp->expected_utf16)
        && (view.flags == exp->expected_flags)
        && (view.text_size == exp->expected_text_size)
        && (view.text != NULL)
        && (memcmp(view.text, exp->expected_text, (size_t)exp->expected_text_size) == 0)
        && (view.image_count == exp->expected_image_count);

    if (ok && exp->expect_missing_img) {
        ikb_image_info_t img;
        const char *alt = NULL;
        uint8_t dummy_pix[16];
        ok = ((view.flags & IKC_FLAG_HAS_MISSING_IMAGES) != 0u)
            && (ikc_view_image(&view, 0u, &img, &alt) == IKB_OK)
            && (img.pixel_fmt == (uint8_t)IKB_PIX_NONE)
            && ((img.flags & IKB_IMG_FLAG_SOURCE_MISSING) != 0u)
            && (exp->expected_alt != NULL)
            && (img.alt_len == strlen(exp->expected_alt))
            && (alt != NULL)
            && (memcmp(alt, exp->expected_alt, (size_t)img.alt_len) == 0)
            && (ikc_decode_image(&cr, &img, alloc, IKB_PIX_L8, IKB_DITHER_NONE,
                                 dummy_pix, sizeof(dummy_pix)) == IKB_ERR_NOT_FOUND);
    }

    alloc->free(alloc->ctx, owner);
    return ok;
}

static void test_standalone_ikc_unaffected_by_corrupt_ikb(void) {
    enum { k_book_chapters = 10u };
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();

    /* 1. Build valid standalone 101.ikc (normal chapter with UTF-16 count incl. surrogate pair) */
    const char *text101 = "第一百零一章 独立章节\n即使整书损坏，独立缓存仍应完整可读。\xF0\x9F\x93\x96";
    const uint32_t text101_len = (uint32_t)strlen(text101);
    ikb_grow_io_t g_101;
    ikc_header_t hdr101;
    {
        ikc_build_meta_t m101;
        memset(&m101, 0, sizeof(m101));
        m101.chapter_uid   = 101u;
        m101.flags         = 0u;
        m101.text_codec    = IKB_CODEC_RAW;
        m101.compute_utf16 = true;
        m101.text          = text101;
        m101.text_size     = text101_len;

        ikb_io_t dst101;
        ikb_grow_io_init(&g_101, true /* write-only */, &dst101);
        CHECK(ikc_write(&dst101, &m101, NULL, NULL, alloc, &hdr101) == IKB_OK);
        CHECK(hdr101.chapter_uid == 101u);
        CHECK(hdr101.char_count_utf16 == 32u);
        CHECK(hdr101.flags == 0u);
    }

    /* 2. Build valid standalone 103.ikc (with IKC_FLAG_HAS_MISSING_IMAGES) */
    const char *text103 = "第一百零三章 缺图独立章节\n\xEF\xBF\xBC\n正文在缺图占位之后继续。";
    const uint32_t text103_len = (uint32_t)strlen(text103);
    const char *alt103 = "离线缺图占位";
    ikb_grow_io_t g_103;
    ikc_header_t hdr103;
    {
        const char *ph = strstr(text103, "\xEF\xBF\xBC");
        CHECK(ph != NULL);
        ikc_image_input_t img103;
        memset(&img103, 0, sizeof(img103));
        img103.text_offset = (uint32_t)(ph - text103);
        img103.orig_w      = 480u;
        img103.orig_h      = 320u;
        img103.pixel_fmt   = IKB_PIX_NONE;
        img103.codec       = IKB_CODEC_RAW;
        img103.flags       = IKB_IMG_FLAG_SOURCE_MISSING;
        img103.alt         = alt103;
        img103.alt_len     = (uint16_t)strlen(alt103);

        ikc_build_meta_t m103;
        memset(&m103, 0, sizeof(m103));
        m103.chapter_uid   = 103u;
        m103.flags         = IKC_FLAG_TEXT_VERBATIM;
        m103.text_codec    = IKB_CODEC_RAW;
        m103.compute_utf16 = true;
        m103.text          = text103;
        m103.text_size     = text103_len;
        m103.images        = &img103;
        m103.image_count   = 1u;

        ikb_io_t dst103;
        ikb_grow_io_init(&g_103, true /* write-only */, &dst103);
        CHECK(ikc_write(&dst103, &m103, NULL, NULL, alloc, &hdr103) == IKB_OK);
        CHECK(hdr103.chapter_uid == 103u);
        CHECK(hdr103.char_count_utf16 == 28u);
        CHECK(hdr103.flags == (IKC_FLAG_TEXT_VERBATIM | IKC_FLAG_HAS_IMAGES | IKC_FLAG_HAS_MISSING_IMAGES));
    }

    const standalone_ikc_expect_t exp101 = {
        g_101.data, g_101.size, text101, text101_len,
        101u, hdr101.char_count_utf16, hdr101.flags, 0u, false, NULL
    };
    const standalone_ikc_expect_t exp103 = {
        g_103.data, g_103.size, text103, text103_len,
        103u, hdr103.char_count_utf16, hdr103.flags, 1u, true, alt103
    };

    /* 3. Build valid book.ikb with 10 chapters (UIDs 101..110; 102 & 103 missing in book.ikb;
     *    101, 104, 105..110 embedded) so ikb_scan_index reads 2 batches (8 + 2 entries). */
    ikb_grow_io_t g_book;
    {
        uint8_t meta_tlv[256];
        size_t meta_len = 0u;
        const char *title = "独立章节隔离验收整书";
        const char *bid   = "p2-1-standalone-isolation-book";
        CHECK(ikb_meta_append_str(meta_tlv, sizeof(meta_tlv), &meta_len,
                                  IKB_META_TITLE, title, strlen(title)) == IKB_OK);
        CHECK(ikb_meta_append_str(meta_tlv, sizeof(meta_tlv), &meta_len,
                                  IKB_META_BOOK_ID, bid, strlen(bid)) == IKB_OK);

        ikb_book_meta_buf_t mbuf = { meta_tlv, (uint32_t)meta_len, 0u };
        ikb_io_t book_dst;
        ikb_grow_io_init(&g_book, true /* write-only */, &book_dst);

        ikb_merger_t merger;
        CHECK(ikb_merge_begin(&merger, &book_dst, &mbuf, NULL, NULL, 0u, k_book_chapters, alloc) == IKB_OK);

        /* Index 0: embedded 101.ikc */
        ikb_mem_io_t m101_ro;
        ikb_io_t io101_ro;
        ikb_mem_io_init_ro(&m101_ro, g_101.data, g_101.size, &io101_ro);
        CHECK(ikb_merge_add_ikc(&merger, &io101_ro, true) == IKB_OK);

        /* Index 1 & 2: missing placeholders for UIDs 102 & 103 */
        CHECK(ikb_merge_add_missing(&merger, 102u, 1024u) == IKB_OK);
        CHECK(ikb_merge_add_missing(&merger, 103u, 2048u) == IKB_OK);

        /* Index 3..9: embedded chapters 104..110 */
        uint8_t ch_buf[512];
        for (uint32_t uid = 104u; uid <= 110u; uid++) {
            char ch_txt[96];
            int n = snprintf(ch_txt, sizeof(ch_txt), "第%u章 整书内嵌正文\n用于 P2-1 隔离测试。", uid);
            CHECK(n > 0 && (size_t)n < sizeof(ch_txt));

            ikc_build_meta_t cmeta;
            memset(&cmeta, 0, sizeof(cmeta));
            cmeta.chapter_uid   = uid;
            cmeta.text_codec    = IKB_CODEC_RAW;
            cmeta.compute_utf16 = true;
            cmeta.text          = ch_txt;
            cmeta.text_size     = (uint32_t)n;

            ikb_mem_io_t ch_mem;
            ikb_io_t ch_io;
            ikb_mem_io_init_rw(&ch_mem, ch_buf, 0u, sizeof(ch_buf), &ch_io);
            CHECK(ikc_write(&ch_io, &cmeta, NULL, NULL, NULL, NULL) == IKB_OK);
            CHECK(ikb_merge_add_ikc(&merger, &ch_io, true) == IKB_OK);
        }

        CHECK(ikb_merge_finish(&merger) == IKB_OK);
    }

    ikb_chapter_entry_t staged[k_book_chapters];
    ikb_chapter_entry_t published[k_book_chapters];
    scan_collector_t col;
    memset(&col, 0, sizeof(col));
    col.staged    = staged;
    col.published = published;
    col.capacity  = k_book_chapters;

    /* 4. Baseline: standalone 101.ikc / 103.ikc AND valid book.ikb all succeed */
    CHECK(verify_standalone_ikc(&exp101));
    CHECK(verify_standalone_ikc(&exp103));
    {
        ikb_mem_io_t base_mem;
        ikb_io_t base_io, wrapped_io;
        counted_io_t cio;
        ikb_mem_io_init_ro(&base_mem, g_book.data, g_book.size, &base_io);
        counted_io_init(&cio, &base_io, &wrapped_io);

        ikb_reader_t br;
        CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
        CHECK(br.hdr.chapter_count == k_book_chapters);
        counted_io_set_sections(&cio, &br.hdr);
        counted_io_reset_index_seq(&cio, br.hdr.index_offset, true);

        CHECK(scan_and_publish(&br, &col) == IKB_OK);
        CHECK(cio.index_reads == 2u && cio.index_seq_ok);
        CHECK(col.order_ok && col.callbacks_seen == k_book_chapters);
        CHECK(col.published_valid && col.published_count == k_book_chapters);
        CHECK(col.published[0].chapter_uid == 101u && !ikb_chapter_entry_is_missing(&col.published[0]));
        CHECK(col.published[1].chapter_uid == 102u && ikb_chapter_entry_is_missing(&col.published[1]));
        CHECK(col.published[2].chapter_uid == 103u && ikb_chapter_entry_is_missing(&col.published[2]));
        CHECK(col.published[3].chapter_uid == 104u && !ikb_chapter_entry_is_missing(&col.published[3]));
        CHECK(col.published[4].chapter_uid == 105u && !ikb_chapter_entry_is_missing(&col.published[4]));

        ikc_reader_t emb_ch;
        CHECK(ikb_open_chapter(&br, 0u, &emb_ch) == IKB_OK && emb_ch.hdr.chapter_uid == 101u);
        void *emb_owner = NULL;
        ikc_chapter_view_t emb_view;
        CHECK(ikc_load_meta_and_text(&emb_ch, alloc, alloc, &emb_owner, &emb_view) == IKB_OK);
        CHECK(emb_view.text_size == text101_len && memcmp(emb_view.text, text101, text101_len) == 0);
        alloc->free(alloc->ctx, emb_owner);

        CHECK(ikb_open_chapter(&br, 2u, &emb_ch) == IKB_ERR_NOT_FOUND);
        CHECK(ikb_open_chapter(&br, 3u, &emb_ch) == IKB_OK && emb_ch.hdr.chapter_uid == 104u);
        CHECK(ikb_open_chapter(&br, 4u, &emb_ch) == IKB_OK && emb_ch.hdr.chapter_uid == 105u);
    }

    uint8_t *mut = (uint8_t *)malloc(g_book.size);
    CHECK(mut != NULL);
    const uint64_t idx_off = get_u64_le(g_book.data + 0x48u);

    /* 5. Fault (a): Corrupt book.ikb file header (bad magic & bad header CRC) */
    {
        ikb_mem_io_t mut_mem;
        ikb_io_t mut_io;
        ikb_reader_t br;

        /* (a1) Bad magic -> IKB_ERR_FORMAT */
        memcpy(mut, g_book.data, g_book.size);
        mut[0] ^= 0xFFu;
        ikb_mem_io_init_ro(&mut_mem, mut, g_book.size, &mut_io);
        CHECK(ikb_open(&br, &mut_io, NULL) == IKB_ERR_FORMAT);
        CHECK(verify_standalone_ikc(&exp101));
        CHECK(verify_standalone_ikc(&exp103));

        /* (a2) Valid magic, corrupted header CRC -> IKB_ERR_CRC */
        memcpy(mut, g_book.data, g_book.size);
        mut[0x08u] ^= 0x01u;
        ikb_mem_io_init_ro(&mut_mem, mut, g_book.size, &mut_io);
        CHECK(ikb_open(&br, &mut_io, NULL) == IKB_ERR_CRC);
        CHECK(verify_standalone_ikc(&exp101));
        CHECK(verify_standalone_ikc(&exp103));
    }

    /* 6. Fault (b): Corrupt book.ikb index CRC -> ikb_scan_index returns IKB_ERR_CRC,
     *    pre-CRC callbacks are NOT published as verified slices. */
    {
        ikb_mem_io_t mut_mem;
        ikb_io_t base_io, wrapped_io;
        counted_io_t cio;
        ikb_reader_t br;

        /* (b1) Flip byte in last index entry without updating index_crc32 */
        memcpy(mut, g_book.data, g_book.size);
        mut[idx_off + (k_book_chapters - 1u) * IKB_INDEX_ENTRY_SIZE + 0x0Cu] ^= 0x01u;
        ikb_mem_io_init_ro(&mut_mem, mut, g_book.size, &base_io);
        counted_io_init(&cio, &base_io, &wrapped_io);
        CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
        counted_io_set_sections(&cio, &br.hdr);

        memset(published, 0, sizeof(published));
        col.published_valid = false;
        col.published_count = 0u;
        CHECK(scan_and_publish(&br, &col) == IKB_ERR_CRC);
        CHECK(cio.index_reads == 2u);
        CHECK(col.callbacks_seen == k_book_chapters);
        CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);
        CHECK(verify_standalone_ikc(&exp101));
        CHECK(verify_standalone_ikc(&exp103));

        /* (b2) Corrupt hdr.index_crc32 directly (with resealed header CRC) */
        memcpy(mut, g_book.data, g_book.size);
        mut[0x54u] ^= 0x5Au;
        reseal_ikb_hdr_crc(mut);
        ikb_mem_io_init_ro(&mut_mem, mut, g_book.size, &base_io);
        counted_io_init(&cio, &base_io, &wrapped_io);
        CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
        counted_io_set_sections(&cio, &br.hdr);

        memset(published, 0, sizeof(published));
        col.published_valid = false;
        col.published_count = 0u;
        CHECK(scan_and_publish(&br, &col) == IKB_ERR_CRC);
        CHECK(cio.index_reads == 2u);
        CHECK(col.callbacks_seen == k_book_chapters);
        CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);
        CHECK(verify_standalone_ikc(&exp101));
        CHECK(verify_standalone_ikc(&exp103));
    }

    /* 7. Fault (c): Underlying read_at I/O error partway through ikb_scan_index
     *    (batch 1 visits 8 entries, batch 2 fails with IKB_ERR_IO) -> staged callbacks
     *    are NOT published, standalone 101.ikc / 103.ikc remain unaffected. */
    {
        ikb_mem_io_t base_mem;
        ikb_io_t base_io, wrapped_io;
        counted_io_t cio;
        ikb_mem_io_init_ro(&base_mem, g_book.data, g_book.size, &base_io);
        counted_io_init(&cio, &base_io, &wrapped_io);

        ikb_reader_t br;
        CHECK(ikb_open(&br, &wrapped_io, NULL) == IKB_OK);
        counted_io_set_sections(&cio, &br.hdr);
        cio.fail_on_index_read = 2u;
        cio.fail_err           = IKB_ERR_IO;

        memset(published, 0, sizeof(published));
        col.published_valid = false;
        col.published_count = 0u;
        CHECK(scan_and_publish(&br, &col) == IKB_ERR_IO);
        CHECK(cio.index_reads == 2u);
        CHECK(col.callbacks_seen == 8u);
        CHECK(col.staged_count == 0u && !col.published_valid && col.published_count == 0u);
        CHECK(verify_standalone_ikc(&exp101));
        CHECK(verify_standalone_ikc(&exp103));
    }

    free(mut);
    ikb_grow_io_free(&g_book);
    ikb_grow_io_free(&g_103);
    ikb_grow_io_free(&g_101);
}

int main(void) {
    printf("Running test_format\n");

    RUN_TEST(test_golden_determinism);
    RUN_TEST(test_ikc_roundtrip_and_views);
    RUN_TEST(test_verbatim_and_ext_utf16);
    RUN_TEST(test_ikb_streaming_truncation_cover_and_missing);
    RUN_TEST(test_cli_zero_transcode_and_recovery);
    RUN_TEST(test_negative_and_tamper_cases);
    RUN_TEST(test_ikb_scan_index_1000_entries_and_uid_lookup);
    RUN_TEST(test_ikb_scan_index_fault_injection);
    RUN_TEST(test_standalone_ikc_unaffected_by_corrupt_ikb);

    printf("test_format summary: %d/%d passed\n", g_tests_run - g_tests_failed, g_tests_run);
    return (g_tests_failed == 0) ? 0 : 1;
}
