#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "font_builtin.h"
#include "font_ttf.h"
#include "ikb/ikb_book.h"
#include "ikb/ikb_chapter.h"
#include "ikb/ikb_codec.h"
#include "ikb_stdio.h"
#include "image_stb.h"
#include "reader/rd_layout.h"
#include "reader/rd_render.h"
#include "reader/rd_session.h"
#include "reader/rd_source.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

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

/* -------------------------------------------------------------------------
 * In-memory chapter builder & loaded-view test fixture
 * ------------------------------------------------------------------------- */
typedef struct {
    const uint8_t *blobs[16];
    size_t         blob_lens[16];
} test_blob_set_t;

static ikb_err_t emit_test_blob(uint16_t image_index, ikb_sink_fn write_fn, void *sink, void *ctx) {
    const test_blob_set_t *bs = (const test_blob_set_t *)ctx;
    if (bs == NULL || image_index >= 16u || bs->blobs[image_index] == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    return write_fn(sink, bs->blobs[image_index], bs->blob_lens[image_index]);
}

typedef struct {
    ikb_grow_io_t      grow;
    ikb_mem_io_t       mem;
    ikb_io_t           ro_io;
    ikc_reader_t       reader;
    void              *owner_buf;
    ikc_chapter_view_t view;
} test_ikc_fixture_t;

static bool build_ikc_fixture(test_ikc_fixture_t *fx,
                              const ikc_build_meta_t *meta,
                              const test_blob_set_t *blobs) {
    memset(fx, 0, sizeof(*fx));
    ikb_io_t wio;
    ikb_grow_io_init(&fx->grow, true, &wio);

    ikc_header_t hdr;
    ikb_err_t err = ikc_write(&wio, meta,
                              blobs != NULL ? emit_test_blob : NULL,
                              (void *)blobs,
                              ikb_stdio_alloc_ptr(), &hdr);
    if (err != IKB_OK) {
        ikb_grow_io_free(&fx->grow);
        return false;
    }

    ikb_mem_io_init_ro(&fx->mem, fx->grow.data, fx->grow.size, &fx->ro_io);
    if (ikc_open(&fx->reader, &fx->ro_io, NULL) != IKB_OK) {
        ikb_grow_io_free(&fx->grow);
        return false;
    }
    if (ikc_load_meta_and_text(&fx->reader, ikb_stdio_alloc_ptr(),
                               ikb_stdio_alloc_ptr(),
                               &fx->owner_buf, &fx->view) != IKB_OK) {
        ikb_grow_io_free(&fx->grow);
        return false;
    }
    return true;
}

static void free_ikc_fixture(test_ikc_fixture_t *fx) {
    if (fx == NULL) return;
    free(fx->owner_buf);
    ikb_grow_io_free(&fx->grow);
    memset(fx, 0, sizeof(*fx));
}

static uint32_t decode_first_cp(const char *s, uint32_t len) {
    if (len == 0u) return 0u;
    const uint8_t *p = (const uint8_t *)s;
    if (p[0] < 0x80u) return p[0];
    if (p[0] < 0xE0u && len >= 2u) {
        return (((uint32_t)(p[0] & 0x1Fu)) << 6) | (uint32_t)(p[1] & 0x3Fu);
    }
    if (p[0] < 0xF0u && len >= 3u) {
        return (((uint32_t)(p[0] & 0x0Fu)) << 12)
             | (((uint32_t)(p[1] & 0x3Fu)) << 6)
             | (uint32_t)(p[2] & 0x3Fu);
    }
    return 0u;
}

static uint32_t decode_last_cp(const char *s, uint32_t len) {
    if (len == 0u) return 0u;
    const uint8_t *p = (const uint8_t *)s;
    uint32_t i = len - 1u;
    while (i > 0u && (p[i] & 0xC0u) == 0x80u) {
        i--;
    }
    return decode_first_cp((const char *)(p + i), len - i);
}

/* Shape recorder for rd_shape_line verification */
typedef struct {
    uint32_t cps[128];
    int16_t  xs[128];
    int16_t  bys[128];
    int16_t  advs[128];
    uint8_t  styles[128];
    uint16_t count;

    uint16_t img_indices[16];
    int16_t  img_xs[16];
    int16_t  img_ys[16];
    uint16_t img_ws[16];
    uint16_t img_hs[16];
    bool     img_alts[16];
    uint16_t img_count;
} shape_record_t;

static void rec_on_glyph(int16_t x, int16_t baseline_y, int16_t advance,
                         uint32_t codepoint, const rd_face_t *face,
                         uint8_t style_flags, void *ctx) {
    (void)face;
    shape_record_t *r = (shape_record_t *)ctx;
    if (r->count < 128u) {
        r->cps[r->count]    = codepoint;
        r->xs[r->count]     = x;
        r->bys[r->count]    = baseline_y;
        r->advs[r->count]   = advance;
        r->styles[r->count] = style_flags;
        r->count++;
    }
}

static void rec_on_inline_img(int16_t x, int16_t y, uint16_t draw_w, uint16_t draw_h,
                              uint16_t image_index, const ikb_image_info_t *info,
                              bool is_alt_placeholder, void *ctx) {
    (void)info;
    shape_record_t *r = (shape_record_t *)ctx;
    if (r->img_count < 16u) {
        r->img_indices[r->img_count] = image_index;
        r->img_xs[r->img_count]      = x;
        r->img_ys[r->img_count]      = y;
        r->img_ws[r->img_count]      = draw_w;
        r->img_hs[r->img_count]      = draw_h;
        r->img_alts[r->img_count]    = is_alt_placeholder;
        r->img_count++;
    }
}

/* -------------------------------------------------------------------------
 * 1. CJK Kinsoku: curly quotes “”‘’, indivisible —— / …… / ⋯⋯, hanging punct
 * ------------------------------------------------------------------------- */
static void test_kinsoku_quotes_dashes_and_hang(void) {
    rd_builtin_font_t bf;
    rd_font_t font;
    rd_builtin_font_init(&bf, &font);

    /* At size_px=20, builtin em_width=20. Content width = 200 -> 10 em per line.
     * indent_em = 0 so every line holds exact 10 fullwidth chars (200 px). */
    rd_layout_cfg_t cfg;
    rd_layout_cfg_default(&cfg);
    cfg.base_size_px  = 20u;
    cfg.margin_left   = 20u;
    cfg.margin_right  = 20u;
    cfg.viewport_w    = 240u; /* content_w = 200 = 10 em */
    cfg.viewport_h    = 600u;
    cfg.indent_em     = 0u;
    cfg.hang_punct    = false;

    /* Paragraph 1: 9 chars + opening quote “ (U+201C) + 你好” -> “ MUST NOT end line 1!
     * Paragraph 2: 9 chars + ‘单引号’ -> ‘ MUST NOT end line!
     * Paragraph 3: 10 chars + closing ” (U+201D) -> ” MUST NOT start line 2 (pulls 10th char down)!
     * Paragraph 4: 9 chars + —— (2 chars) -> —— is indivisible & NO_START, so 9th char + —— move to line 2 together!
     * Paragraph 5: 9 chars + …… (2 chars) -> …… is indivisible & NO_START!
     * Paragraph 6: 9 chars + ⋯⋯ (2 chars) -> ⋯⋯ is indivisible & NO_START! */
    const char *text =
        "一二三四五六七八九“你好”结束\n"
        "一二三四五六七八九‘世界’结束\n"
        "“一二三四五六七八九”后续文字\n"
        "一二三四五六七八九——破折号\n"
        "一二三四五六七八九……省略号\n"
        "一二三四五六七八九⋯⋯中线号";

    ikc_build_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid = 1u;
    meta.text        = text;
    meta.text_size   = (uint32_t)strlen(text);

    test_ikc_fixture_t fx;
    CHECK(build_ikc_fixture(&fx, &meta, NULL));

    rd_layout_t layout;
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.item_count == 12u);

    for (uint32_t i = 0u; i < layout.item_count; i++) {
        const rd_item_t *it = &layout.items[i];
        uint32_t first_cp = decode_first_cp(fx.view.text + it->text_offset, it->text_len);
        uint32_t last_cp  = decode_last_cp(fx.view.text + it->text_offset, it->text_len);

        /* Opening quotes ‘ “ must NEVER end a line */
        CHECK(last_cp != 0x201Cu);
        CHECK(last_cp != 0x2018u);

        /* Closing quotes ’ ” and — / … / ⋯ must NEVER start a wrapped continuation line */
        if ((it->flags & RD_ITEM_FLAG_PARA_START) == 0u) {
            CHECK(first_cp != 0x201Du);
            CHECK(first_cp != 0x2019u);
            CHECK(first_cp != 0x2014u);
            CHECK(first_cp != 0x2026u);
            CHECK(first_cp != 0x22EFu);
        }

        /* Indivisible pairs —— / …… / ⋯⋯ must never end with a lone first half */
        if (last_cp == 0x2014u || last_cp == 0x2026u || last_cp == 0x22EFu) {
            CHECK(it->text_len >= 6u);
        }
    }
    rd_layout_free(&layout);
    free_ikc_fixture(&fx);

    /* Test hanging punctuation: 10 fullwidth chars (200 px) + halfwidth ',' (10 px).
     * At em_width=20, 35% em = 7 px -> 10 px exceeds 7 px; at em_width=20 with content_w=204:
     * 10 CJK chars = 200 px, ',' = 10 px -> 210 px <= 204 + 7 (211 px)!
     * With hang_punct=true and margin_right=20 (>= 7), ',' hangs on line 1 (1 line total)!
     * With margin_right=4 (< 7 = 35% em), hang_punct auto-disables -> wraps to 2 lines! */
    const char *htext = "一二三四五六七八九十,";
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid = 2u;
    meta.text        = htext;
    meta.text_size   = (uint32_t)strlen(htext);
    CHECK(build_ikc_fixture(&fx, &meta, NULL));

    cfg.hang_punct   = true;
    cfg.margin_left  = 20u;
    cfg.margin_right = 20u;
    cfg.viewport_w   = 244u; /* content_w = 204 */
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.item_count == 1u);
    CHECK(layout.items[0].w == 210);
    rd_layout_free(&layout);

    /* Narrow right margin (< 35% em = 7 px) auto-disables hanging punctuation! */
    cfg.margin_right = 4u;
    cfg.viewport_w   = 228u; /* content_w = 204 unchanged! */
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.item_count == 2u);
    rd_layout_free(&layout);

    free_ikc_fixture(&fx);
}

/* -------------------------------------------------------------------------
 * 2. Western UAX #14 word wrap, hyphens (- / U+2010), and U+00AD soft hyphen
 * ------------------------------------------------------------------------- */
static void test_western_wrap_and_soft_hyphen(void) {
    rd_builtin_font_t bf;
    rd_font_t font;
    rd_builtin_font_init(&bf, &font);

    /* At size_px=20, ASCII advance = 10 px. content_w = 120 px (12 ASCII chars/line). */
    rd_layout_cfg_t cfg;
    rd_layout_cfg_default(&cfg);
    cfg.base_size_px = 20u;
    cfg.margin_left  = 10u;
    cfg.margin_right = 10u;
    cfg.viewport_w   = 140u; /* content_w = 120 px */
    cfg.viewport_h   = 400u;
    cfg.indent_em    = 0u;
    cfg.justify      = false;

    /* Paragraph 1: unbroken U+00AD ("ab\u00ADcd") + broken U+00AD ("super\u00ADcalifrag")
     * Paragraph 2: hyphen break after '-' and U+2010 ("well-known state\u2010of\u2010art")
     * Paragraph 3: internal apostrophe & numeric ("don't 3.14159") */
    const char *text =
        "ab\xC2\xAD" "cd super\xC2\xAD" "califrag\n"
        "superwell-known\n"
        "state\xE2\x80\x90" "of\xE2\x80\x90" "the\xE2\x80\x90" "art\n"
        "a don't 12,345.67";

    ikc_build_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid = 10u;
    meta.text        = text;
    meta.text_size   = (uint32_t)strlen(text);

    test_ikc_fixture_t fx;
    CHECK(build_ikc_fixture(&fx, &meta, NULL));

    rd_layout_t layout;
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.item_count >= 5u);

    /* Line 0 should contain "ab\u00ADcd super\u00AD" broken at second U+00AD:
     *   "abcd" = 4 chars (40px) + ' ' (10px) + "super" (50px) + '-' (10px) = 110 px <= 120 px!
     *   First U+00AD (inside "ab\u00ADcd") is UNBROKEN -> zero width & NOT drawn;
     *   Second U+00AD (after "super") IS BROKEN -> RD_ITEM_FLAG_SOFT_HYPHEN & draws '-'! */
    const rd_item_t *l0 = &layout.items[0];
    CHECK((l0->flags & RD_ITEM_FLAG_SOFT_HYPHEN) != 0u);
    CHECK(l0->w == 110);

    rd_shape_cb_t scb = { rec_on_glyph, rec_on_inline_img };
    shape_record_t rec;
    memset(&rec, 0, sizeof(rec));
    int16_t shaped_w = 0;
    CHECK(rd_shape_line(&layout, l0, &font, &scb, &rec, &shaped_w) == IKB_OK);
    CHECK(shaped_w == 110);
    /* Expected shaped characters on line 0: 'a','b','c','d',' ','s','u','p','e','r','-' (11 chars, zero 0xAD!) */
    CHECK(rec.count == 11u);
    CHECK(rec.cps[0] == 'a' && rec.cps[1] == 'b' && rec.cps[2] == 'c' && rec.cps[3] == 'd');
    CHECK(rec.cps[10] == '-');

    /* Check hyphen break in Paragraph 2 ('-') and Paragraph 3 (U+2010) */
    bool saw_ascii_hyphen_end = false;
    bool saw_u2010_hyphen_end = false;
    for (uint32_t i = 0u; i < layout.item_count; i++) {
        uint32_t lcp = decode_last_cp(fx.view.text + layout.items[i].text_offset,
                                      layout.items[i].text_len);
        if (lcp == '-') saw_ascii_hyphen_end = true;
        if (lcp == 0x2010u) saw_u2010_hyphen_end = true;
    }
    CHECK(saw_ascii_hyphen_end && saw_u2010_hyphen_end);

    /* Check "don't" was NOT split at apostrophe */
    bool saw_intact_dont = false;
    for (uint32_t i = 0u; i < layout.item_count; i++) {
        const char *ls = fx.view.text + layout.items[i].text_offset;
        uint32_t ll = layout.items[i].text_len;
        if (ll >= 5u) {
            for (uint32_t k = 0u; k + 5u <= ll; k++) {
                if (memcmp(ls + k, "don't", 5u) == 0) {
                    saw_intact_dont = true;
                }
            }
        }
    }
    CHECK(saw_intact_dont);

    rd_layout_free(&layout);
    free_ikc_fixture(&fx);
}

/* -------------------------------------------------------------------------
 * 3. cjk_latin_gap, Bresenham justification, and avoid_lone_last_char guards
 * ------------------------------------------------------------------------- */
static void test_cjk_latin_gap_justify_and_lone_char(void) {
    rd_builtin_font_t bf;
    rd_font_t font;
    rd_builtin_font_init(&bf, &font);

    rd_layout_cfg_t cfg;
    rd_layout_cfg_default(&cfg);
    cfg.base_size_px  = 20u; /* em=20, ASCII=10, auto cjk_latin_gap = 20/5 = 4 px */
    cfg.margin_left   = 20u;
    cfg.margin_right  = 20u;
    cfg.viewport_w    = 240u; /* content_w = 200 */
    cfg.viewport_h    = 600u;
    cfg.indent_em     = 0u;
    cfg.cjk_latin_gap = -1;
    cfg.justify       = false;

    /* Paragraph 1: "中AB文" -> 20 + 4(gap) + 10 + 10 + 4(gap) + 20 = 68 px
     * Paragraph 2: "中 AB 文" -> 20 + 10(' ') + 10 + 10 + 10(' ') + 20 = 80 px (NO extra cjk_latin_gap!) */
    const char *gtext = "中AB文\n中 AB 文";
    ikc_build_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid = 20u;
    meta.text        = gtext;
    meta.text_size   = (uint32_t)strlen(gtext);

    test_ikc_fixture_t fx;
    CHECK(build_ikc_fixture(&fx, &meta, NULL));

    rd_layout_t layout;
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.item_count == 2u);
    CHECK(layout.items[0].w == 68);
    CHECK(layout.items[1].w == 80);
    rd_layout_free(&layout);
    free_ikc_fixture(&fx);

    /* Justification & avoid_lone_last_char:
     * With content_w = 210 px (10.5 em) and em = 20 px:
     * 11 CJK chars ("一二三四五六七八九十末"):
     *   Without avoid_lone_last_char: line 0 = 10 chars (200 px, slack=10 <= 35% of 210=73.5 -> justified to 210 px!),
     *                                 line 1 = 1 lone char "末" (20 px).
     *   With avoid_lone_last_char: pulls 1 char down -> line 0 = 9 chars (180 px, slack=30 <= 73.5 -> justified to 210 px!),
     *                                                   line 1 = 2 chars "十末" (40 px, not justified)! */
    const char *jtext = "一二三四五六七八九十末。";
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid = 21u;
    meta.text        = jtext;
    meta.text_size   = (uint32_t)strlen(jtext);
    CHECK(build_ikc_fixture(&fx, &meta, NULL));

    cfg.viewport_w           = 250u; /* content_w = 210 */
    cfg.justify              = true;
    cfg.hang_punct           = false;
    cfg.avoid_lone_last_char = false;
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.item_count == 2u);
    CHECK((layout.items[0].flags & RD_ITEM_FLAG_JUSTIFY) != 0u);
    CHECK(layout.items[0].w == 210);
    CHECK(layout.items[0].text_len == 30u); /* 10 CJK chars */
    CHECK(layout.items[1].text_len == 6u);  /* "末。" = 1 CJK + 1 punct */
    CHECK((layout.items[1].flags & RD_ITEM_FLAG_JUSTIFY) == 0u);

    /* Verify shaped glyphs on justified line 0 end at exact x0 + 210 */
    rd_shape_cb_t scb = { rec_on_glyph, rec_on_inline_img };
    shape_record_t rec;
    memset(&rec, 0, sizeof(rec));
    CHECK(rd_shape_line(&layout, &layout.items[0], &font, &scb, &rec, NULL) == IKB_OK);
    CHECK(rec.count == 10u);
    CHECK(rec.xs[9] + rec.advs[9] == layout.items[0].x + 210);
    rd_layout_free(&layout);

    /* Enable avoid_lone_last_char -> pulls 10th char down so line 1 has 2 CJK chars + '。'! */
    cfg.avoid_lone_last_char = true;
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.item_count == 2u);
    CHECK(layout.items[0].text_len == 27u); /* 9 CJK chars */
    CHECK(layout.items[0].w == 210);        /* still justified cleanly! */
    CHECK(layout.items[1].text_len == 9u);  /* "十末。" */
    rd_layout_free(&layout);
    free_ikc_fixture(&fx);

    /* Guard 1: U+2028 soft break before lone char MUST NOT pull across U+2028!
     * Guard 2: slack > 35% avail_w (e.g. content_w=80 = 4 em, 4 chars on line 0 + 1 char on line 1 -> pulling 1 leaves 3 chars=60, slack=20 <= 28;
     *          at content_w=62 (3.1 em), 3 chars=60 on line 0 + 1 char on line 1 -> pulling 1 leaves 2 chars=40, slack=22 > 35% of 62 = 21.7 -> BLOCKED!)
     * Guard 3: pulling 1 char would leave opening quote “ at end of line 0 -> BLOCKED! */
    const char *g13_text =
        "一二三\xE2\x80\xA8" "孤\n"
        "一二三孤\n"
        "一“二孤";
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid = 22u;
    meta.text        = g13_text;
    meta.text_size   = (uint32_t)strlen(g13_text);
    CHECK(build_ikc_fixture(&fx, &meta, NULL));

    cfg.viewport_w           = 102u; /* content_w = 62 px (3.1 em) */
    cfg.avoid_lone_last_char = true;
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.item_count == 6u);
    /* Para 1 (U+2028): line 0 = 4 chars? Wait: content_w=62 fits 3 chars, let's check Para 2 & Para 3! */
    /* Para 2 ("一二三孤"): line 0 has 3 chars (9 bytes), Guard 2 blocks pulling 3rd char (slack 22/62 > 35%)! */
    /* Para 3 ("一“二孤"): "一“二" = 3 chars (9 bytes) on line 0, "孤" (3 bytes) on line 1;
     *   even if slack allowed, pulling "二" would leave "“" at end of line 0 (Guard 3)! */
    CHECK(layout.items[2].text_len == 9u); /* "一二三" unpulled due to Guard 2 */
    CHECK(layout.items[3].text_len == 3u); /* "孤" */
    CHECK(layout.items[4].text_len == 9u); /* "一“二" unpulled due to Guard 2 & Guard 3 */
    CHECK(layout.items[5].text_len == 3u); /* "孤" */
    rd_layout_free(&layout);

    /* Test Guard 3 specifically when Guard 2 WOULD allow pulling (content_w = 200 = 10 em):
     * "一二三四五六七八“九孤" -> 11 chars: line 0 has "一二三四五六七八“九" (10 chars), line 1 has "孤" (1 char).
     * Pulling "九" would leave "“" at end of line 0 -> Guard 3 MUST reject pulling (or pull “九 together? Spec §8.3(3) Guard 3 says:
     * "3. 拉走 1 字后，上一行新的末尾字符不是避尾标点" -> do not pull!). */
    free_ikc_fixture(&fx);
    const char *g3_only = "一二三四五六七八“九孤";
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid = 23u;
    meta.text        = g3_only;
    meta.text_size   = (uint32_t)strlen(g3_only);
    CHECK(build_ikc_fixture(&fx, &meta, NULL));
    cfg.viewport_w = 240u; /* content_w = 200 (10 em) */
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.item_count == 2u);
    CHECK(decode_last_cp(fx.view.text + layout.items[0].text_offset, layout.items[0].text_len) != 0x201Cu);
    rd_layout_free(&layout);
    free_ikc_fixture(&fx);
}

/* -------------------------------------------------------------------------
 * 4. Block & Inline Spans: U+2028, Heading keep-with-next, nested QUOTE max(arg),
 *    CODE_BLOCK tabs, ALIGN innermost, HR, SUP/SUB/UNDERLINE/STRIKE, Footnotes
 * ------------------------------------------------------------------------- */
static void test_spans_headings_quotes_code_and_footnotes(void) {
    rd_builtin_font_t bf;
    rd_font_t font;
    rd_builtin_font_init(&bf, &font);

    /* Test Heading keep-with-next:
     * Viewport content_h = 100 px (margin_top=10, margin_bottom=10, viewport_h=120).
     * At size=20, normal line_h = 26, line_gap = 9, para_gap = 16.
     * Para 1 (2 lines): y=10..36, y=45..71.
     * Heading h2 (size=26 -> line_h=34): gap before = 9 + 19 = 28 -> y = 99..133 (or if 1 line para 1: y=10..36,
     *   Heading h3 (size=23 -> line_h=30): y = 36 + 9 + 19 = 64..94 <= 110 (fits on Page 0!).
     *   Next body line (h=26): y = 94 + 9 + 13 = 116..142 > 110 (overflows Page 0!).
     *   Keep-with-next MUST push the Heading from Page 0 to top of Page 1 so Page 0 has ONLY Para 1,
     *   and Page 1 starts with Heading followed by Body!) */
    const char *ktext = "前序正文段落\n小节标题\n标题后的正文第一行";
    uint32_t off_p1 = 0u;
    uint32_t len_p1 = (uint32_t)strlen("前序正文段落");
    uint32_t off_h  = len_p1 + 1u;
    uint32_t len_h  = (uint32_t)strlen("小节标题");

    ikb_span_t h_span = { off_h, len_h, (uint8_t)IKB_SPAN_HEADING, 3u, 0u };
    ikc_build_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid = 30u;
    meta.text        = ktext;
    meta.text_size   = (uint32_t)strlen(ktext);
    meta.spans       = &h_span;
    meta.span_count  = 1u;
    (void)off_p1;

    test_ikc_fixture_t fx;
    CHECK(build_ikc_fixture(&fx, &meta, NULL));

    rd_layout_cfg_t cfg;
    rd_layout_cfg_default(&cfg);
    cfg.base_size_px  = 20u;
    cfg.margin_left   = 10u;
    cfg.margin_right  = 10u;
    cfg.margin_top    = 10u;
    cfg.margin_bottom = 10u;
    cfg.viewport_w    = 260u;
    cfg.viewport_h    = 115u; /* content_bottom = 105: Para1(10..36) + H3(64..94) fits, Body overflows -> pushes H3! */

    rd_layout_t layout;
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.page_count == 2u);
    const rd_item_t *p0_items = NULL;
    uint32_t p0_cnt = 0u;
    const rd_item_t *p1_items = NULL;
    uint32_t p1_cnt = 0u;
    CHECK(rd_layout_page_items(&layout, 0u, &p0_items, &p0_cnt) == IKB_OK);
    CHECK(rd_layout_page_items(&layout, 1u, &p1_items, &p1_cnt) == IKB_OK);
    CHECK(p0_cnt == 1u); /* Only Para 1 remains on Page 0! */
    CHECK(p1_cnt == 2u); /* Heading + following body line are together on Page 1! */
    CHECK(p1_items[0].heading_level == 3u);
    CHECK(p1_items[0].y == 10); /* Shifted cleanly to margin_top of Page 1! */
    rd_layout_free(&layout);
    free_ikc_fixture(&fx);

    /* Rich block/inline spans + footnotes + U+2028 + CODE_BLOCK tabs + nested QUOTE + HR + ALIGN */
    const char *rtext =
        "主标题\n"                        /* H1 centered */
        "诗句第一行\xE2\x80\xA8" "诗句第二行\n" /* U+2028 soft break */
        "外层引用\n内层引用\n"               /* Nested QUOTE arg=1 and arg=2 -> depth = max(1,2) = 2 (NOT 3!) */
        "\n"                               /* HR on empty paragraph */
        "a\tb\n\tc\n"                      /* CODE_BLOCK with tabs */
        "右对齐行\n"                        /* Outer ALIGN=CENTER, inner ALIGN=RIGHT -> RIGHT wins! */
        "样式文字与脚注测试";                 /* BOLD, UNDERLINE, STRIKE, SUP, SUB + 2 footnotes */

    uint32_t o_h1   = 0u;
    uint32_t l_h1   = (uint32_t)strlen("主标题");
    uint32_t o_poem = l_h1 + 1u;
    uint32_t l_poem = (uint32_t)strlen("诗句第一行\xE2\x80\xA8" "诗句第二行");
    uint32_t o_q1   = o_poem + l_poem + 1u;
    uint32_t l_q1   = (uint32_t)strlen("外层引用");
    uint32_t o_q2   = o_q1 + l_q1 + 1u;
    uint32_t l_q2   = (uint32_t)strlen("内层引用");
    uint32_t l_qall = l_q1 + 1u + l_q2;
    uint32_t o_hr   = o_q1 + l_qall + 1u; /* points to '\n' of empty paragraph */
    uint32_t o_code = o_hr + 1u;
    uint32_t l_code = (uint32_t)strlen("a\tb\n\tc");
    uint32_t o_aln  = o_code + l_code + 1u;
    uint32_t l_aln  = (uint32_t)strlen("右对齐行");
    uint32_t o_inl  = o_aln + l_aln + 1u;
    uint32_t l_inl  = (uint32_t)strlen("样式文字与脚注测试");

    /* Spans sorted strictly by (text_offset ASC, length DESC, kind ASC, arg ASC) */
    ikb_span_t spans[] = {
        { o_h1,       l_h1,          (uint8_t)IKB_SPAN_HEADING,    1u, 0u },
        { o_q1,       l_qall,        (uint8_t)IKB_SPAN_QUOTE,      1u, 0u },
        { o_q2,       l_q2,          (uint8_t)IKB_SPAN_QUOTE,      2u, 0u },
        { o_hr,       0u,            (uint8_t)IKB_SPAN_HR,         0u, 0u },
        { o_code,     l_code,        (uint8_t)IKB_SPAN_CODE_BLOCK, 0u, 0u },
        { o_aln,      l_aln + 1u + l_inl, (uint8_t)IKB_SPAN_ALIGN, (uint8_t)IKB_ALIGN_CENTER, 0u },
        { o_aln,      l_aln,         (uint8_t)IKB_SPAN_ALIGN,      (uint8_t)IKB_ALIGN_RIGHT,  0u },
        { o_inl,      6u,            (uint8_t)IKB_SPAN_BOLD,       0u, 0u },
        { o_inl + 6u, 6u,            (uint8_t)IKB_SPAN_UNDERLINE,  0u, 0u },
        { o_inl + 12u,3u,            (uint8_t)IKB_SPAN_STRIKE,     0u, 0u },
        { o_inl + 15u,6u,            (uint8_t)IKB_SPAN_SUP,        0u, 0u },
        { o_inl + 21u,6u,            (uint8_t)IKB_SPAN_SUB,        0u, 0u }
    };

    ikc_footnote_input_t fns[] = {
        { o_inl + 6u, "第一条注释内容", (uint16_t)strlen("第一条注释内容"), 0u },
        { o_inl + l_inl, "第二条注释内容", (uint16_t)strlen("第二条注释内容"), 0u }
    };

    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid    = 31u;
    meta.text           = rtext;
    meta.text_size      = (uint32_t)strlen(rtext);
    meta.spans          = spans;
    meta.span_count     = (uint32_t)(sizeof(spans) / sizeof(spans[0]));
    meta.footnotes      = fns;
    meta.footnote_count = 2u;

    CHECK(build_ikc_fixture(&fx, &meta, NULL));

    rd_layout_cfg_default(&cfg);
    cfg.base_size_px = 20u;
    cfg.margin_left  = 20u;
    cfg.margin_right = 20u;
    cfg.viewport_w   = 340u; /* content_w = 300 */
    cfg.viewport_h   = 900u;

    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.page_count == 1u);

    /* H1 centered: x > margin_left */
    CHECK(layout.items[0].heading_level == 1u);
    CHECK(layout.items[0].x > 20);

    /* U+2028 poem lines: item[1] has indent (20 + 40 = 60), item[2] after U+2028 has NO indent (x == 20)
     * and NO para_gap (y2 - (y1 + h1) == eff_line_gap), and neither is justified! */
    CHECK(layout.items[1].x == 60);
    CHECK(layout.items[2].x == 20);
    CHECK(layout.items[2].y - (layout.items[1].y + layout.items[1].h) == layout.eff_line_gap);
    CHECK((layout.items[1].flags & RD_ITEM_FLAG_JUSTIFY) == 0u);

    /* Nested QUOTE: item[3] has quote_depth == 1, item[4] has quote_depth == 2 (max(1,2)=2, NOT 1+2=3!) */
    CHECK(layout.items[3].quote_depth == 1u);
    CHECK(layout.items[4].quote_depth == 2u);
    CHECK(layout.items[4].x == 20 + 2 * 20 + 2 * 20); /* margin_left + quote(2em) + first-line indent(2em) */

    /* HR item[5]: centered 40% width (300 * 40 / 100 = 120 px) */
    CHECK(layout.items[5].kind == (uint8_t)RD_ITEM_HR);
    CHECK(layout.items[5].w == 120);

    /* CODE_BLOCK tab stops: item[6] is "a\tb", item[7] is "\tc".
     * ASCII advance = 10 px -> 4-space tab stop = 40 px!
     * In BOTH "a\tb" and "\tc", 'b' and 'c' MUST start at exact dx = 40 px (x = 20 + 40 = 60)! */
    rd_shape_cb_t scb = { rec_on_glyph, rec_on_inline_img };
    shape_record_t r_code1, r_code2;
    memset(&r_code1, 0, sizeof(r_code1));
    memset(&r_code2, 0, sizeof(r_code2));
    CHECK(rd_shape_line(&layout, &layout.items[6], &font, &scb, &r_code1, NULL) == IKB_OK);
    CHECK(rd_shape_line(&layout, &layout.items[7], &font, &scb, &r_code2, NULL) == IKB_OK);
    CHECK(r_code1.count == 2u && r_code1.cps[0] == 'a' && r_code1.cps[1] == 'b');
    CHECK(r_code2.count == 1u && r_code2.cps[0] == 'c');
    CHECK(r_code1.xs[1] == 60);
    CHECK(r_code2.xs[0] == 60);

    /* Innermost ALIGN=RIGHT wins over outer ALIGN=CENTER on item[8] ("右对齐行", 4*20=80 px -> x = 20 + 300 - 80 = 240)! */
    CHECK(layout.items[8].x == 240);

    /* Inline SUP/SUB baseline offsets & footnotes ① ② on item[9] */
    shape_record_t r_inl;
    memset(&r_inl, 0, sizeof(r_inl));
    CHECK(rd_shape_line(&layout, &layout.items[9], &font, &scb, &r_inl, NULL) == IKB_OK);
    bool saw_fn1 = false, saw_fn2 = false, saw_sup = false, saw_sub = false;
    int16_t normal_by = r_inl.bys[0];
    for (uint16_t i = 0u; i < r_inl.count; i++) {
        if (r_inl.cps[i] == 0x2460u) saw_fn1 = true;
        if (r_inl.cps[i] == 0x2461u) saw_fn2 = true;
        if ((r_inl.styles[i] & (uint8_t)RD_STYLE_SUP) != 0u && r_inl.cps[i] != 0x2460u && r_inl.cps[i] != 0x2461u) {
            CHECK(r_inl.bys[i] < normal_by);
            saw_sup = true;
        }
        if ((r_inl.styles[i] & (uint8_t)RD_STYLE_SUB) != 0u) {
            CHECK(r_inl.bys[i] > normal_by);
            saw_sub = true;
        }
    }
    CHECK(saw_fn1 && saw_fn2 && saw_sup && saw_sub);

    rd_page_footnote_t pnotes[4];
    uint16_t fn_cnt = rd_layout_page_footnotes(&layout, 0u, pnotes, 4u);
    CHECK(fn_cnt == 2u);
    CHECK(pnotes[0].footnote_index == 0u && pnotes[1].footnote_index == 1u);
    CHECK(memcmp(pnotes[0].text, "第一条注释内容", pnotes[0].text_len) == 0);

    /* Rasterize in L8, I4, and I1: verify 0xEC code box fill in L8 vs 1px border in I1 */
    uint8_t *l8_px = (uint8_t *)malloc(340u * 900u);
    uint16_t i4_stride = 0u, i1_stride = 0u;
    (void)ikb_pixel_calc_stride(IKB_PIX_I4, 340u, &i4_stride);
    (void)ikb_pixel_calc_stride(IKB_PIX_I1, 340u, &i1_stride);
    uint8_t *i4_px = (uint8_t *)malloc((size_t)i4_stride * 900u);
    uint8_t *i1_px = (uint8_t *)malloc((size_t)i1_stride * 900u);
    CHECK(l8_px != NULL && i4_px != NULL && i1_px != NULL);

    rd_fb_t fb_l8 = { l8_px, 340u, 900u, 340u, IKB_PIX_L8 };
    rd_fb_t fb_i4 = { i4_px, 340u, 900u, i4_stride, IKB_PIX_I4 };
    rd_fb_t fb_i1 = { i1_px, 340u, 900u, i1_stride, IKB_PIX_I1 };

    CHECK(rd_raster_page(&layout, 0u, &fx.reader, &font, NULL, NULL,
                         ikb_stdio_alloc_ptr(), &fb_l8, NULL, NULL, NULL) == IKB_OK);
    CHECK(rd_raster_page(&layout, 0u, &fx.reader, &font, NULL, NULL,
                         ikb_stdio_alloc_ptr(), &fb_i4, NULL, NULL, NULL) == IKB_OK);
    CHECK(rd_raster_page(&layout, 0u, &fx.reader, &font, NULL, NULL,
                         ikb_stdio_alloc_ptr(), &fb_i1, NULL, NULL, NULL) == IKB_OK);

    /* Right side of code block row (y = items[6].y + 2, x = 300) should have 0xEC background fill in L8 */
    int32_t sample_y = (int32_t)layout.items[6].y + 2;
    CHECK(l8_px[sample_y * 340 + 300] == 0xECu);
    /* And row padding invariant holds on every I4 and I1 row */
    for (uint16_t y = 0u; y < 900u; y++) {
        CHECK(ikb_pixel_row_padding_valid(IKB_PIX_I4, i4_px + (size_t)y * i4_stride, 340u, i4_stride));
        CHECK(ikb_pixel_row_padding_valid(IKB_PIX_I1, i1_px + (size_t)y * i1_stride, 340u, i1_stride));
    }

    free(l8_px);
    free(i4_px);
    free(i1_px);
    rd_layout_free(&layout);

    /* Test footnote_style == 1 ([注1]) and footnote prohibit-line-start gluing */
    cfg.footnote_style = (uint8_t)RD_FOOTNOTE_BRACKET;
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    memset(&r_inl, 0, sizeof(r_inl));
    CHECK(rd_shape_line(&layout, &layout.items[9], &font, &scb, &r_inl, NULL) == IKB_OK);
    bool saw_zhu = false;
    for (uint16_t i = 0u; i < r_inl.count; i++) {
        if (r_inl.cps[i] == 0x6CE8u) saw_zhu = true;
    }
    CHECK(saw_zhu);
    rd_layout_free(&layout);
    free_ikc_fixture(&fx);
}

/* -------------------------------------------------------------------------
 * 5. Multiple inline images, block images, FULL_PAGE, PNG decode & CRC fault
 *    tolerance, and DITHERED resize anti-moiré box-average + Bayer4 path
 * ------------------------------------------------------------------------- */
typedef struct {
    uint8_t *data;
    size_t   len;
} mem_png_t;

static void collect_png_cb(void *context, void *data, int size) {
    mem_png_t *m = (mem_png_t *)context;
    if (size <= 0) return;
    uint8_t *nb = (uint8_t *)realloc(m->data, m->len + (size_t)size);
    if (nb == NULL) return;
    memcpy(nb + m->len, data, (size_t)size);
    m->data = nb;
    m->len += (size_t)size;
}

static void test_images_inline_fullpage_fault_and_antimoire(void) {
    rd_builtin_font_t bf;
    rd_font_t font;
    rd_builtin_font_init(&bf, &font);

    rd_image_decoder_t img_dec;
    rd_stb_image_decoder_init(&img_dec);

    /* Build 2 inline I4 images (24x24), 1 missing/NONE inline image, 1 PNG block image (40x30),
     * 1 NONE/SOURCE_MISSING block image with alt, and 1 FULL_PAGE L8 image (120x160)! */
    uint8_t inline_i4[12u * 24u];
    memset(inline_i4, 0x44, sizeof(inline_i4));

    uint8_t png_src_l8[40u * 30u];
    for (size_t i = 0u; i < sizeof(png_src_l8); i++) {
        png_src_l8[i] = (uint8_t)((i * 7u) & 0xFFu);
    }
    mem_png_t png_blob = { NULL, 0u };
    CHECK(stbi_write_png_to_func(collect_png_cb, &png_blob, 40, 30, 1, png_src_l8, 40) != 0);
    CHECK(png_blob.data != NULL && png_blob.len > 0u);

    uint8_t full_l8[120u * 160u];
    memset(full_l8, 0x80, sizeof(full_l8));

    /* Text:
     *   "图标\uFFFC与\uFFFC及缺\uFFFC同排\n\uFFFC\n\uFFFC\n\uFFFC\n尾段" */
    const char *itext =
        "图标\xEF\xBF\xBC" "与\xEF\xBF\xBC" "及缺\xEF\xBF\xBC" "同排\n"
        "\xEF\xBF\xBC\n"
        "\xEF\xBF\xBC\n"
        "\xEF\xBF\xBC\n"
        "尾段";

    uint32_t o_il0 = (uint32_t)strlen("图标");
    uint32_t o_il1 = o_il0 + 3u + (uint32_t)strlen("与");
    uint32_t o_il2 = o_il1 + 3u + (uint32_t)strlen("及缺");
    uint32_t o_blk_png  = o_il2 + 3u + (uint32_t)strlen("同排") + 1u;
    uint32_t o_blk_miss = o_blk_png + 4u;
    uint32_t o_blk_full = o_blk_miss + 4u;

    ikc_image_input_t imgs[6];
    memset(imgs, 0, sizeof(imgs));
    /* #0 inline I4 */
    imgs[0].text_offset = o_il0;
    imgs[0].orig_w = 24u; imgs[0].orig_h = 24u;
    imgs[0].enc_w  = 24u; imgs[0].enc_h  = 24u; imgs[0].stride = 12u;
    imgs[0].pixel_fmt = (uint8_t)IKB_PIX_I4; imgs[0].codec = (uint8_t)IKB_CODEC_RAW;
    imgs[0].flags = IKB_IMG_FLAG_IS_INLINE;
    imgs[0].raw_size = sizeof(inline_i4);

    /* #1 second inline I4 on same line */
    imgs[1] = imgs[0];
    imgs[1].text_offset = o_il1;

    /* #2 third inline image on same line: NONE / SOURCE_MISSING -> 1 em box */
    imgs[2].text_offset = o_il2;
    imgs[2].pixel_fmt   = (uint8_t)IKB_PIX_NONE;
    imgs[2].flags       = IKB_IMG_FLAG_IS_INLINE | IKB_IMG_FLAG_SOURCE_MISSING;
    imgs[2].alt         = "缺";
    imgs[2].alt_len     = (uint16_t)strlen("缺");

    /* #3 block PNG passthrough */
    imgs[3].text_offset = o_blk_png;
    imgs[3].orig_w = 40u; imgs[3].orig_h = 30u;
    imgs[3].enc_w  = 40u; imgs[3].enc_h  = 30u; imgs[3].stride = 0u;
    imgs[3].pixel_fmt = (uint8_t)IKB_PIX_PNG; imgs[3].codec = (uint8_t)IKB_CODEC_RAW;
    imgs[3].alt = "PNG插图"; imgs[3].alt_len = (uint16_t)strlen("PNG插图");
    imgs[3].raw_size = (uint32_t)png_blob.len;

    /* #4 block NONE / SOURCE_MISSING with alt */
    imgs[4].text_offset = o_blk_miss;
    imgs[4].orig_w = 100u; imgs[4].orig_h = 40u;
    imgs[4].pixel_fmt = (uint8_t)IKB_PIX_NONE;
    imgs[4].flags = IKB_IMG_FLAG_SOURCE_MISSING;
    imgs[4].alt = "MissingAlt"; imgs[4].alt_len = 10u;

    /* #5 FULL_PAGE image -> forces page break before & after! */
    imgs[5].text_offset = o_blk_full;
    imgs[5].orig_w = 120u; imgs[5].orig_h = 160u;
    imgs[5].enc_w  = 120u; imgs[5].enc_h  = 160u; imgs[5].stride = 120u;
    imgs[5].pixel_fmt = (uint8_t)IKB_PIX_L8; imgs[5].codec = (uint8_t)IKB_CODEC_RAW;
    imgs[5].flags = IKB_IMG_FLAG_FULL_PAGE;
    imgs[5].raw_size = sizeof(full_l8);

    test_blob_set_t bs;
    memset(&bs, 0, sizeof(bs));
    bs.blobs[0] = inline_i4; bs.blob_lens[0] = sizeof(inline_i4);
    bs.blobs[1] = inline_i4; bs.blob_lens[1] = sizeof(inline_i4);
    bs.blobs[3] = png_blob.data; bs.blob_lens[3] = png_blob.len;
    bs.blobs[5] = full_l8;   bs.blob_lens[5] = sizeof(full_l8);

    ikc_build_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid = 40u;
    meta.text        = itext;
    meta.text_size   = (uint32_t)strlen(itext);
    meta.images      = imgs;
    meta.image_count = 6u;

    test_ikc_fixture_t fx;
    CHECK(build_ikc_fixture(&fx, &meta, &bs));
    CHECK((fx.view.flags & IKC_FLAG_HAS_MISSING_IMAGES) != 0u);

    rd_layout_cfg_t cfg;
    rd_layout_cfg_default(&cfg);
    cfg.base_size_px  = 16u;
    cfg.margin_left   = 12u;
    cfg.margin_right  = 12u;
    cfg.margin_top    = 12u;
    cfg.margin_bottom = 12u;
    cfg.viewport_w    = 240u;
    cfg.viewport_h    = 320u;
    cfg.indent_em     = 0u;

    rd_layout_t layout;
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    /* Page 0: inline-images line + PNG block + Missing block
     * Page 1: FULL_PAGE image alone (bleeding across 240x320!)
     * Page 2: "尾段" */
    CHECK(layout.page_count == 3u);

    /* Verify all 3 inline images appear on line 0 via rd_shape_line! */
    rd_shape_cb_t scb = { rec_on_glyph, rec_on_inline_img };
    shape_record_t rec;
    memset(&rec, 0, sizeof(rec));
    CHECK(rd_shape_line(&layout, &layout.items[0], &font, &scb, &rec, NULL) == IKB_OK);
    CHECK(rec.img_count == 3u);
    CHECK(!rec.img_alts[0] && !rec.img_alts[1] && rec.img_alts[2]);
    CHECK(rec.img_ws[2] == (uint16_t)layout.normal_em_width); /* 1 em missing inline box */

    /* Verify FULL_PAGE image on page 1 fills (240, 320) ignoring margins */
    const rd_item_t *p1_items = NULL;
    uint32_t p1_cnt = 0u;
    CHECK(rd_layout_page_items(&layout, 1u, &p1_items, &p1_cnt) == IKB_OK);
    CHECK(p1_cnt == 1u);
    CHECK(p1_items[0].x == 0 && p1_items[0].y == 0);
    CHECK(p1_items[0].w == 240 && p1_items[0].h == 320);

    /* Rasterize page 0 with PNG decoder, AND then corrupt PNG blob in memory to verify
     * single-image CRC fault tolerance (page still succeeds & renders alt box + text!) */
    uint8_t *fb_px = (uint8_t *)malloc(240u * 320u);
    CHECK(fb_px != NULL);
    rd_fb_t fb = { fb_px, 240u, 320u, 240u, IKB_PIX_L8 };
    rd_image_cache_t icache;
    rd_image_cache_init(&icache, ikb_stdio_alloc_ptr());

    CHECK(rd_raster_page(&layout, 0u, &fx.reader, &font, &img_dec, &icache,
                         ikb_stdio_alloc_ptr(), &fb, NULL, NULL, NULL) == IKB_OK);
    rd_image_cache_clear(&icache);

    /* Corrupt 1 byte inside PNG blob on disk buffer -> ikc_read_image_blob returns IKB_ERR_CRC,
     * rd_raster_page MUST still return IKB_OK and render alt placeholder + remaining text! */
    ikb_image_info_t png_info;
    CHECK(ikc_view_image(&fx.view, 3u, &png_info, NULL) == IKB_OK);
    fx.grow.data[png_info.data_offset] ^= 0xFFu;
    CHECK(rd_raster_page(&layout, 0u, &fx.reader, &font, &img_dec, &icache,
                         ikb_stdio_alloc_ptr(), &fb, NULL, NULL, NULL) == IKB_OK);

    rd_image_cache_clear(&icache);
    free(fb_px);
    free(png_blob.data);
    rd_layout_free(&layout);
    free_ikc_fixture(&fx);

    /* Test DITHERED resize anti-moiré path:
     * Build an 80x80 I1 checkerboard (even pixels = 0, odd pixels = 1 -> 50% halftone gray)
     * with IKB_IMG_FLAG_DITHERED!
     * Downscale into a narrower viewport where avail_w = 50 (so draw = 50x50 != 80x80).
     * Under L8 output, box-averaging the 80x80 checkerboard to 50x50 MUST produce smooth
     * mid-gray interior pixels (around 100..155), NEVER pure 0/255 moiré stripes! */
    uint8_t checker_i1[10u * 80u]; /* stride = 80/8 = 10 B */
    for (uint32_t y = 0u; y < 80u; y++) {
        uint8_t pat = ((y & 1u) == 0u) ? 0xAAu : 0x55u;
        memset(checker_i1 + y * 10u, pat, 10u);
    }

    ikc_image_input_t dimg;
    memset(&dimg, 0, sizeof(dimg));
    dimg.text_offset = 0u;
    dimg.orig_w = 80u; dimg.orig_h = 80u;
    dimg.enc_w  = 80u; dimg.enc_h  = 80u; dimg.stride = 10u;
    dimg.pixel_fmt = (uint8_t)IKB_PIX_I1;
    dimg.codec     = (uint8_t)IKB_CODEC_RAW;
    dimg.flags     = IKB_IMG_FLAG_DITHERED;
    dimg.raw_size  = sizeof(checker_i1);

    memset(&bs, 0, sizeof(bs));
    bs.blobs[0] = checker_i1;
    bs.blob_lens[0] = sizeof(checker_i1);

    const char *dtext = "\xEF\xBF\xBC";
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid = 41u;
    meta.text        = dtext;
    meta.text_size   = 3u;
    meta.images      = &dimg;
    meta.image_count = 1u;

    CHECK(build_ikc_fixture(&fx, &meta, &bs));

    rd_layout_cfg_default(&cfg);
    cfg.base_size_px  = 16u;
    cfg.margin_left   = 10u;
    cfg.margin_right  = 10u;
    cfg.margin_top    = 10u;
    cfg.margin_bottom = 10u;
    cfg.viewport_w    = 70u; /* content_w = 50 -> scales 80x80 down to 50x50! */
    cfg.viewport_h    = 120u;

    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.items[0].w == 50 && layout.items[0].h == 50);

    uint8_t anti_l8[70u * 120u];
    rd_fb_t anti_fb = { anti_l8, 70u, 120u, 70u, IKB_PIX_L8 };
    CHECK(rd_raster_page(&layout, 0u, &fx.reader, &font, NULL, NULL,
                         ikb_stdio_alloc_ptr(), &anti_fb, NULL, NULL, NULL) == IKB_OK);

    /* Sample interior 30x30 region of the scaled 50x50 image: every pixel must be smooth mid-gray! */
    int32_t ix0 = layout.items[0].x + 10;
    int32_t iy0 = layout.items[0].y + 10;
    for (int32_t py = iy0; py < iy0 + 30; py++) {
        for (int32_t px = ix0; px < ix0 + 30; px++) {
            uint8_t v = anti_l8[py * 70 + px];
            CHECK(v >= 96u && v <= 160u);
        }
    }

    rd_layout_free(&layout);
    free_ikc_fixture(&fx);
}

/* -------------------------------------------------------------------------
 * 6. TEXT_VERBATIM: \n\n & U+200B-only zero-height paragraphs, mid-para block
 *    image split, default-ignorable zero-width, and ext UTF-16 offset roundtrip
 * ------------------------------------------------------------------------- */
static void test_text_verbatim_rules(void) {
    rd_builtin_font_t bf;
    rd_font_t font;
    rd_builtin_font_init(&bf, &font);

    /* Sanitize raw online stream containing \r\n\r\n (becomes \u200B\n\u200B\n),
     * leading U+200B before U+3000 fullwidth indent, mid-paragraph block U+FFFC,
     * and embedded U+200D / U+FEFF / U+FE0F / U+2060 default-ignorables! */
    const char *raw_src =
        "第一段文字\r\n\r\n"
        "\xE2\x80\x8B\xE3\x80\x80\xE3\x80\x80" "自带缩进段\n\n"
        "前半段文字不拉伸\xEF\xBF\xBC" "后半段无缩进无段距\xE2\x80\x8D\xEF\xBB\xBF\xEF\xB8\x8F\xE2\x81\xA0" "结尾";

    size_t san_len = 0u;
    CHECK(ikc_sanitize_verbatim_utf8(raw_src, strlen(raw_src), false, NULL, 0u, &san_len) == IKB_OK);
    char *san_buf = (char *)malloc(san_len + 1u);
    CHECK(san_buf != NULL);
    CHECK(ikc_sanitize_verbatim_utf8(raw_src, strlen(raw_src), false, san_buf, san_len, &san_len) == IKB_OK);
    san_buf[san_len] = '\0';

    /* Find the mid-paragraph U+FFFC offset */
    uint32_t img_off = 0u;
    for (size_t i = 0u; i + 3u <= san_len; i++) {
        if ((uint8_t)san_buf[i] == 0xEFu
            && (uint8_t)san_buf[i + 1u] == 0xBFu
            && (uint8_t)san_buf[i + 2u] == 0xBCu) {
            img_off = (uint32_t)i;
            break;
        }
    }
    CHECK(img_off > 0u);

    uint8_t blk_i4[20u * 30u];
    memset(blk_i4, 0x99, sizeof(blk_i4));
    ikc_image_input_t bimg;
    memset(&bimg, 0, sizeof(bimg));
    bimg.text_offset = img_off;
    bimg.orig_w = 40u; bimg.orig_h = 30u;
    bimg.enc_w  = 40u; bimg.enc_h  = 30u; bimg.stride = 20u;
    bimg.pixel_fmt = (uint8_t)IKB_PIX_I4;
    bimg.codec     = (uint8_t)IKB_CODEC_RAW;
    bimg.flags     = 0u; /* BLOCK image in the middle of a paragraph! */
    bimg.raw_size  = sizeof(blk_i4);

    test_blob_set_t bs;
    memset(&bs, 0, sizeof(bs));
    bs.blobs[0] = blk_i4;
    bs.blob_lens[0] = sizeof(blk_i4);

    ikc_build_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.chapter_uid   = 50u;
    meta.flags         = IKC_FLAG_TEXT_VERBATIM;
    meta.compute_utf16 = true;
    meta.text          = san_buf;
    meta.text_size     = (uint32_t)san_len;
    meta.images        = &bimg;
    meta.image_count   = 1u;

    test_ikc_fixture_t fx;
    CHECK(build_ikc_fixture(&fx, &meta, &bs));

    rd_layout_cfg_t cfg;
    rd_layout_cfg_default(&cfg);
    cfg.base_size_px = 20u;
    cfg.margin_left  = 20u;
    cfg.margin_right = 20u;
    cfg.viewport_w   = 300u;
    cfg.viewport_h   = 800u;
    cfg.indent_em    = 2u;
    cfg.justify      = true;

    rd_layout_t layout;
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);

    /* Expected items (ZERO RD_ITEM_EMPTY_PARA items despite \r\n\r\n and \n\n!):
     *   item[0]: "第一段文字\u200B" (indented by 2 em -> x = 20 + 40 = 60)
     *   item[1]: "\u200B　　自带缩进段" (starts with U+200B + U+3000 -> NO duplicate indent_em! x == 20,
     *            and gap from item[0] is ONLY 1 para_gap, zero extra gap from U+200B empty paragraph!)
     *   item[2]: "前半段文字不拉伸" (pre-image split -> NOT justified!)
     *   item[3]: RD_ITEM_BLOCK_IMAGE (40x30 centered)
     *   item[4]: "后半段无缩进无段距...结尾" (post-image split -> NO first-line indent x == 20,
     *            NO para_gap: y4 - (y3 + h3) == eff_line_gap, and default-ignorables emit ZERO glyphs!) */
    CHECK(layout.item_count == 5u);
    for (uint32_t i = 0u; i < layout.item_count; i++) {
        CHECK(layout.items[i].kind != (uint8_t)RD_ITEM_EMPTY_PARA);
    }

    CHECK(layout.items[0].x == 60);
    CHECK(layout.items[1].x == 20);
    CHECK(layout.items[1].y - (layout.items[0].y + layout.items[0].h)
          == layout.eff_line_gap + layout.eff_para_gap);

    CHECK((layout.items[2].flags & RD_ITEM_FLAG_JUSTIFY) == 0u);
    CHECK(layout.items[3].kind == (uint8_t)RD_ITEM_BLOCK_IMAGE);
    CHECK(layout.items[4].x == 20);
    CHECK(layout.items[4].y - (layout.items[3].y + layout.items[3].h) == layout.eff_line_gap);

    /* Verify rd_shape_line emits ZERO default-ignorable glyphs on item[4] */
    rd_shape_cb_t scb = { rec_on_glyph, rec_on_inline_img };
    shape_record_t rec;
    memset(&rec, 0, sizeof(rec));
    CHECK(rd_shape_line(&layout, &layout.items[4], &font, &scb, &rec, NULL) == IKB_OK);
    CHECK(rec.count == 11u); /* exact 11 visible CJK chars: 后半段无缩进无段距结尾 */
    for (uint16_t i = 0u; i < rec.count; i++) {
        CHECK(rec.cps[i] != 0x200Bu && rec.cps[i] != 0x200Du
              && rec.cps[i] != 0xFEFFu && rec.cps[i] != 0xFE0Fu && rec.cps[i] != 0x2060u);
    }

    /* Verify UTF-8 <-> external UTF-16 offset conversion across the mid-para image:
     * At items[4].text_offset (immediately after 3-byte U+FFFC), ext_utf16 equals the image's
     * external insertion point (mapping back to img_off = items[4].text_offset - 3), while any
     * subsequent character offset (e.g. +3 bytes after '后') roundtrips 1-to-1! */
    uint32_t ext_u16 = 0u;
    uint32_t back_u8 = 0u;
    CHECK(ikc_utf8_to_ext_utf16(&fx.view, layout.items[4].text_offset, &ext_u16) == IKB_OK);
    CHECK(ikc_ext_utf16_to_utf8(&fx.view, ext_u16, &back_u8) == IKB_OK);
    CHECK(back_u8 == img_off && back_u8 + 3u == layout.items[4].text_offset);

    uint32_t after_first_char = layout.items[4].text_offset + 3u;
    CHECK(ikc_utf8_to_ext_utf16(&fx.view, after_first_char, &ext_u16) == IKB_OK);
    CHECK(ikc_ext_utf16_to_utf8(&fx.view, ext_u16, &back_u8) == IKB_OK);
    CHECK(back_u8 == after_first_char);

    rd_layout_free(&layout);
    free_ikc_fixture(&fx);
    free(san_buf);
}

/* -------------------------------------------------------------------------
 * 7. rd_session: cross-chapter navigation, missing-chapter placeholder,
 *    keep_adjacent_layouts, and 10-step font-size zoom +/- roundtrip!
 * ------------------------------------------------------------------------- */
typedef struct {
    uint32_t calls;
    uint32_t last_idx;
    uint32_t last_uid;
} missing_spy_t;

static void on_missing_spy(void *ctx, uint32_t chapter_index, uint32_t chapter_uid) {
    missing_spy_t *s = (missing_spy_t *)ctx;
    s->calls++;
    s->last_idx = chapter_index;
    s->last_uid = chapter_uid;
}

static uint64_t fake_clock_us(void *ctx) {
    uint64_t *t = (uint64_t *)ctx;
    *t += 125ull;
    return *t;
}

static void test_session_navigation_missing_and_10step_zoom(void) {
    /* Build a 3-chapter .ikb book:
     *   Chapter 0 (uid=100): long multi-page chapter (~2400 bytes)
     *   Chapter 1 (uid=200): MISSING chapter placeholder (expected 1000 bytes)
     *   Chapter 2 (uid=300): multi-page chapter */
    char ch0_text[3600];
    size_t pos = 0u;
    for (int p = 0; p < 18; p++) {
        int n = snprintf(ch0_text + pos, sizeof(ch0_text) - pos,
                         "第%d段：墨水屏阅读引擎横排图文混排与字号缩放锚点零漂移测试，确保连续调整十次字号后回到初始偏移。%s",
                         p + 1, (p < 17) ? "\n" : "");
        CHECK(n > 0);
        pos += (size_t)n;
    }

    const char *ch2_text = "第三章开头正文，验证跨缺章向后与向前翻页及全书进度计算。\n第二段结尾。";

    ikb_grow_io_t g_ikc0, g_ikc2, g_ikb;
    ikb_io_t io_ikc0, io_ikc2, io_ikb;
    ikb_grow_io_init(&g_ikc0, false, &io_ikc0);
    ikb_grow_io_init(&g_ikc2, false, &io_ikc2);
    ikb_grow_io_init(&g_ikb,  false, &io_ikb);

    ikc_build_meta_t m0, m2;
    memset(&m0, 0, sizeof(m0));
    m0.chapter_uid = 100u;
    m0.text_codec  = (uint8_t)IKB_CODEC_LZ4_RAW;
    m0.text        = ch0_text;
    m0.text_size   = (uint32_t)pos;
    CHECK(ikc_write(&io_ikc0, &m0, NULL, NULL, ikb_stdio_alloc_ptr(), NULL) == IKB_OK);

    memset(&m2, 0, sizeof(m2));
    m2.chapter_uid = 300u;
    m2.text_codec  = (uint8_t)IKB_CODEC_RAW;
    m2.text        = ch2_text;
    m2.text_size   = (uint32_t)strlen(ch2_text);
    CHECK(ikc_write(&io_ikc2, &m2, NULL, NULL, ikb_stdio_alloc_ptr(), NULL) == IKB_OK);

    ikb_merger_t merger;
    CHECK(ikb_merge_begin(&merger, &io_ikb, NULL, NULL, NULL, 0u, 3u, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(ikb_merge_add_ikc(&merger, &io_ikc0, false) == IKB_OK);
    CHECK(ikb_merge_add_missing(&merger, 200u, 1000u) == IKB_OK);
    CHECK(ikb_merge_add_ikc(&merger, &io_ikc2, false) == IKB_OK);
    CHECK(ikb_merge_finish(&merger) == IKB_OK);

    ikb_reader_t book;
    CHECK(ikb_open(&book, &io_ikb, NULL) == IKB_OK);

    rd_ikb_source_t ikb_src;
    rd_source_t source;
    CHECK(rd_source_from_ikb(&ikb_src, &book, ikb_stdio_alloc_ptr(), &source) == IKB_OK);

    rd_builtin_font_t bf;
    rd_font_t font;
    rd_builtin_font_init(&bf, &font);

    missing_spy_t spy = { 0u, 0u, 0u };
    uint64_t clock_val = 1000ull;

    rd_session_cfg_t scfg;
    rd_session_cfg_default(&scfg);
    scfg.source                   = &source;
    scfg.font                     = &font;
    scfg.alloc                    = ikb_stdio_alloc_ptr();
    scfg.keep_adjacent_layouts    = true;
    scfg.full_refresh_interval    = 3u;
    scfg.on_missing_chapter       = on_missing_spy;
    scfg.missing_ctx              = &spy;
    scfg.clock_fn                 = fake_clock_us;
    scfg.clock_ctx                = &clock_val;
    scfg.layout_cfg.viewport_w    = 280u;
    scfg.layout_cfg.viewport_h    = 320u;
    scfg.layout_cfg.margin_left   = 16u;
    scfg.layout_cfg.margin_right  = 16u;
    scfg.layout_cfg.margin_top    = 16u;
    scfg.layout_cfg.margin_bottom = 16u;
    scfg.layout_cfg.base_size_px  = 22u;

    rd_session_t sess;
    CHECK(rd_session_open(&sess, &scfg, NULL) == IKB_OK);

    rd_page_info_t info;
    CHECK(rd_session_get_page_info(&sess, &info) == IKB_OK);
    CHECK(info.chapter_index == 0u && info.chapter_uid == 100u);
    CHECK(info.page_count >= 5u);

    /* Navigate to interior page 2 (non-zero anchor text_offset!) */
    CHECK(rd_session_next_page(&sess) == IKB_OK);
    CHECK(rd_session_next_page(&sess) == IKB_OK);
    CHECK(rd_session_get_page_info(&sess, &info) == IKB_OK);
    uint32_t init_page         = info.page_index;
    uint32_t init_page_count   = info.page_count;
    uint32_t init_text_offset  = info.text_offset;
    CHECK(init_page == 2u && init_text_offset > 0u);

    /* 10-step font-size zoom '+' (22 -> 24 -> ... -> 42), then 10-step zoom '-' (42 -> ... -> 22)! */
    uint16_t cur_sz = 22u;
    uint32_t max_pages_seen = init_page_count;
    for (int step = 0; step < 10; step++) {
        cur_sz = (uint16_t)(cur_sz + 2u);
        CHECK(rd_session_set_font_size(&sess, cur_sz) == IKB_OK);
        CHECK(rd_session_get_page_info(&sess, &info) == IKB_OK);
        if (info.page_count > max_pages_seen) {
            max_pages_seen = info.page_count;
        }
        /* Preserved anchor MUST remain inside [page_start .. page_end)! */
        CHECK(info.text_offset <= init_text_offset && init_text_offset < info.text_end_offset);
    }
    CHECK(max_pages_seen > init_page_count);

    for (int step = 0; step < 10; step++) {
        cur_sz = (uint16_t)(cur_sz - 2u);
        CHECK(rd_session_set_font_size(&sess, cur_sz) == IKB_OK);
    }
    CHECK(cur_sz == 22u);
    CHECK(rd_session_get_page_info(&sess, &info) == IKB_OK);
    CHECK(info.page_count == init_page_count);
    CHECK(info.page_index == init_page);
    CHECK(info.text_offset == init_text_offset); /* EXACT zero-drift return! */

    /* Turn forward to end of Chapter 0, then into Missing Chapter 1, then into Chapter 2 */
    while (info.chapter_index == 0u) {
        CHECK(rd_session_next_page(&sess) == IKB_OK);
        CHECK(rd_session_get_page_info(&sess, &info) == IKB_OK);
    }
    CHECK(info.chapter_index == 1u && info.chapter_uid == 200u);
    CHECK(info.missing_chapter && info.page_count == 1u);
    CHECK(spy.calls == 1u && spy.last_idx == 1u && spy.last_uid == 200u);

    /* Rasterize missing-chapter placeholder page ("本章未缓存") */
    uint8_t *miss_fb_px = (uint8_t *)malloc(280u * 320u);
    CHECK(miss_fb_px != NULL);
    rd_fb_t miss_fb = { miss_fb_px, 280u, 320u, 280u, IKB_PIX_L8 };
    CHECK(rd_session_raster_page(&sess, &miss_fb) == IKB_OK);
    size_t dark_pixels = 0u;
    for (size_t i = 0u; i < 280u * 320u; i++) {
        if (miss_fb_px[i] < 128u) dark_pixels++;
    }
    CHECK(dark_pixels > 100u); /* Border + "本章未缓存" glyphs drawn! */
    free(miss_fb_px);

    /* Advance to Chapter 2 */
    CHECK(rd_session_next_page(&sess) == IKB_OK);
    CHECK(rd_session_get_page_info(&sess, &info) == IKB_OK);
    CHECK(info.chapter_index == 2u && info.chapter_uid == 300u && !info.missing_chapter);
    CHECK(info.progress_permille > 700u);

    /* Backward cross-chapter navigation: Chapter 2 -> Missing Chapter 1 -> LAST page of Chapter 0! */
    CHECK(rd_session_prev_page(&sess) == IKB_OK);
    CHECK(rd_session_get_page_info(&sess, &info) == IKB_OK);
    CHECK(info.chapter_index == 1u && info.missing_chapter);

    CHECK(rd_session_prev_page(&sess) == IKB_OK);
    CHECK(rd_session_get_page_info(&sess, &info) == IKB_OK);
    CHECK(info.chapter_index == 0u);
    CHECK(info.page_index == init_page_count - 1u); /* Landed on LAST page of Chapter 0! */

    rd_session_close(&sess);
    rd_source_ikb_free(&ikb_src);
    ikb_grow_io_free(&g_ikc0);
    ikb_grow_io_free(&g_ikc2);
    ikb_grow_io_free(&g_ikb);
}

/* -------------------------------------------------------------------------
 * 8. Golden .pgm regression check & ikb-render CLI verification
 * ------------------------------------------------------------------------- */
static uint8_t *load_file_bytes(const char *path, size_t *out_len) {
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

static void test_golden_pgm_and_cli(void) {
    char ikc_path[512];
    char golden_path[512];
    snprintf(ikc_path, sizeof(ikc_path), "%s/rich_illustrated.ikc", IKB_TESTDATA_DIR);
    snprintf(golden_path, sizeof(golden_path), "%s/reader_golden_rich.pgm", IKB_TESTDATA_DIR);

    size_t golden_len = 0u;
    uint8_t *golden_bytes = load_file_bytes(golden_path, &golden_len);
    CHECK(golden_bytes != NULL && golden_len > 240u * 320u);

#ifdef IKB_RENDER_BIN
    char tmp_pgm[256];
    char tmp_png[256];
    snprintf(tmp_pgm, sizeof(tmp_pgm), "/tmp/ikb_test_render_%d.pgm", (int)getpid());
    snprintf(tmp_png, sizeof(tmp_png), "/tmp/ikb_test_render_%d.png", (int)getpid());

    char cmd[2048];
    snprintf(cmd, sizeof(cmd),
             "\"%s\" \"%s\" --width 240 --height 320 --size 16 --fmt l8 --out \"%s\" >/dev/null",
             IKB_RENDER_BIN, ikc_path, tmp_pgm);
    int rc = system(cmd);
    CHECK(rc == 0);

    size_t rendered_len = 0u;
    uint8_t *rendered_bytes = load_file_bytes(tmp_pgm, &rendered_len);
    unlink(tmp_pgm);
    CHECK(rendered_bytes != NULL);
    CHECK(rendered_len == golden_len);
    CHECK(memcmp(rendered_bytes, golden_bytes, golden_len) == 0);
    free(rendered_bytes);

    /* Also exercise ikb-render PNG output & I4 format on sample_book.ikb */
    char book_path[512];
    snprintf(book_path, sizeof(book_path), "%s/sample_book.ikb", IKB_TESTDATA_DIR);
    snprintf(cmd, sizeof(cmd),
             "\"%s\" \"%s\" --chapter 0 --page 0 --width 240 --height 320 --size 18 --fmt i4 --out \"%s\" >/dev/null",
             IKB_RENDER_BIN, book_path, tmp_png);
    rc = system(cmd);
    CHECK(rc == 0);
    size_t png_len = 0u;
    uint8_t *png_bytes = load_file_bytes(tmp_png, &png_len);
    unlink(tmp_png);
    CHECK(png_bytes != NULL && png_len > 64u);
    /* PNG magic: 89 50 4E 47 */
    CHECK(png_bytes[0] == 0x89u && png_bytes[1] == 0x50u && png_bytes[2] == 0x4Eu && png_bytes[3] == 0x47u);
    free(png_bytes);
#endif

    free(golden_bytes);
}

/* -------------------------------------------------------------------------
 * 9. Optional real CJK TTF test (MiSans-Regular.ttf if present on machine)
 * ------------------------------------------------------------------------- */
static void test_optional_misans_ttf(void) {
    const char *misans_path = "/Users/han/projects/weread-firmware/tools/ttf-fonts/MiSans/MiSans-Regular.ttf";
    FILE *probe = fopen(misans_path, "rb");
    if (probe == NULL) {
        printf("    (skipped MiSans TTF test: %s not present)\n", misans_path);
        return;
    }
    fclose(probe);

    rd_ttf_font_t ttf;
    rd_font_t font;
    CHECK(rd_ttf_font_open_file(&ttf, misans_path, &font) == IKB_OK);

    char book_path[512];
    snprintf(book_path, sizeof(book_path), "%s/sample_book.ikb", IKB_TESTDATA_DIR);

    ikb_stdio_file_t st_file;
    ikb_io_t io;
    CHECK(ikb_stdio_open_read(&st_file, book_path, &io) == IKB_OK);
    ikb_reader_t book;
    CHECK(ikb_open(&book, &io, NULL) == IKB_OK);
    rd_ikb_source_t ikb_src;
    rd_source_t src;
    CHECK(rd_source_from_ikb(&ikb_src, &book, ikb_stdio_alloc_ptr(), &src) == IKB_OK);

    rd_session_cfg_t scfg;
    rd_session_cfg_default(&scfg);
    scfg.source = &src;
    scfg.font   = &font;
    scfg.alloc  = ikb_stdio_alloc_ptr();
    scfg.layout_cfg.viewport_w   = 684u;
    scfg.layout_cfg.viewport_h   = 1216u;
    scfg.layout_cfg.base_size_px = 28u;

    rd_session_t sess;
    CHECK(rd_session_open(&sess, &scfg, NULL) == IKB_OK);

    /* Rasterize page 0 in GC16-ready I4 format using MiSans-Regular.ttf */
    uint16_t stride = 0u;
    (void)ikb_pixel_calc_stride(IKB_PIX_I4, 684u, &stride);
    uint8_t *fb_px = (uint8_t *)malloc((size_t)stride * 1216u);
    CHECK(fb_px != NULL);
    rd_fb_t fb = { fb_px, 684u, 1216u, stride, IKB_PIX_I4 };
    CHECK(rd_session_raster_page(&sess, &fb) == IKB_OK);

    size_t non_white_bytes = 0u;
    for (size_t i = 0u; i < (size_t)stride * 1216u; i++) {
        if (fb_px[i] != 0xFFu) {
            non_white_bytes++;
        }
    }
    CHECK(non_white_bytes > 500u);

    free(fb_px);
    rd_session_close(&sess);
    rd_source_ikb_free(&ikb_src);
    ikb_stdio_close(&st_file);
    rd_ttf_font_close(&ttf);
}

static void test_line_cursor_boundaries(void) {
    rd_builtin_font_t bf;
    rd_font_t font;
    rd_builtin_font_init(&bf, &font);
    rd_layout_cfg_t cfg;
    rd_layout_cfg_default(&cfg);
    cfg.margin_left = cfg.margin_right = 10u;
    cfg.base_size_px = 20u;
    cfg.indent_em = 0u;
    cfg.viewport_w = 140u;

    /* The hyphen would overflow 120px and the closing quote must not
     * start the next line. Fall back to the first space. */
    const char text[] = "abc defghijk\xC2\xAD  ”";
    ikc_chapter_view_t view = { .text = text, .text_size = sizeof(text) - 1u };
    rd_layout_t layout;
    CHECK(rd_layout_build(&layout, &view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.item_count == 2u && layout.items[0].text_len == 3u);
    CHECK(layout.items[1].text_offset == 4u);
    rd_layout_free(&layout);

    /* The tab alone exceeds the column. Preserve the trailing U+200B
     * in the code line's byte range even on this forced break. */
    cfg.viewport_w = 50u;
    const char code[] = "\t\xE2\x80\x8B";
    const ikb_span_t span = { 0u, sizeof(code) - 1u, IKB_SPAN_CODE_BLOCK, 0u, 0u };
    ikc_build_meta_t meta = { .text = code, .text_size = sizeof(code) - 1u,
                              .spans = &span, .span_count = 1u };
    test_ikc_fixture_t fx;
    CHECK(build_ikc_fixture(&fx, &meta, NULL));
    CHECK(rd_layout_build(&layout, &fx.view, &font, &cfg, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(layout.item_count == 1u && layout.items[0].text_len == meta.text_size);
    rd_layout_free(&layout);
    free_ikc_fixture(&fx);
}

/* Allocation high-water mark counts live payloads, including both buffers
 * during growth. The chapter text and font are owned by the caller. */
typedef struct {
    size_t live, peak, limit;
} heap_meter_t;

static void *meter_alloc(void *ctx, size_t n) {
    heap_meter_t *m = (heap_meter_t *)ctx;
    if (n > m->limit - m->live) return NULL;
    max_align_t *p = (max_align_t *)malloc(sizeof(*p) + n);
    if (p == NULL) return NULL;
    memcpy(p, &n, sizeof(n));
    m->live += n;
    if (m->live > m->peak) m->peak = m->live;
    return p + 1;
}

static void meter_free(void *ctx, void *ptr) {
    if (ptr == NULL) return;
    max_align_t *p = (max_align_t *)ptr - 1;
    size_t n;
    memcpy(&n, p, sizeof(n));
    ((heap_meter_t *)ctx)->live -= n;
    free(p);
}

static void test_long_paragraph_layout_budget(void) {
    rd_builtin_font_t bf;
    rd_font_t font;
    rd_builtin_font_init(&bf, &font);
    rd_layout_cfg_t cfg;
    rd_layout_cfg_default(&cfg);

    const uint32_t n = (512u * 1024u / 3u) * 3u;
    char *text = (char *)malloc(n);
    CHECK(text != NULL);
    for (uint32_t i = 0; i < n; i += 3u) memcpy(text + i, "山", 3u);
    ikc_chapter_view_t view = { .text = text };
    const uint32_t sizes[] = { 30720u, n };
    const uint32_t pages[] = { 22u, 362u };
    const uint32_t lines[] = { 488u, 8323u };
    for (size_t i = 0; i < 2u; i++) {
        heap_meter_t meter = { .limit = (i == 0u ? 24u : 600u) * 1024u };
        ikb_alloc_t alloc = { meter_alloc, meter_free, &meter };
        view.text_size = sizes[i];
        rd_layout_t layout;
        CHECK(rd_layout_build(&layout, &view, &font, &cfg, &alloc) == IKB_OK);
        CHECK(layout.item_count == lines[i] && layout.page_count == pages[i]);
        uint32_t end = 0u;
        for (uint32_t j = 0; j < layout.item_count; j++) {
            const rd_item_t *line = &layout.items[j];
            CHECK(line->text_offset == end && line->text_len > 0u);
            CHECK(line->text_len % 3u == 0u && line->text_len <= 21u * 3u);
            end += line->text_len;
        }
        CHECK(end == sizes[i]);
        printf("    long paragraph: %u bytes, peak %zu, retained %zu\n",
               sizes[i], meter.peak, meter.live);
        rd_layout_free(&layout);
        CHECK(meter.live == 0u);
    }
    free(text);
}

typedef struct {
    ikc_reader_t reader;
    ikb_err_t status;
    unsigned opened, closed;
} download_t;

static uint32_t download_count(void *ctx) {
    (void)ctx;
    return 1u;
}

static ikb_err_t download_meta(void *ctx, uint32_t idx, rd_chapter_meta_t *out) {
    (void)idx;
    download_t *d = (download_t *)ctx;
    *out = (rd_chapter_meta_t){ .chapter_uid = d->reader.hdr.chapter_uid, .missing = true };
    return IKB_OK;
}

static ikb_err_t download_open(void *ctx, uint32_t idx, ikc_reader_t *out) {
    (void)idx;
    download_t *d = (download_t *)ctx;
    if (d->status != IKB_OK) return d->status;
    d->opened++;
    *out = d->reader;
    return IKB_OK;
}

static void download_close(void *ctx, uint32_t idx, ikc_reader_t *ch) {
    (void)idx;
    (void)ch;
    ((download_t *)ctx)->closed++;
}

static void test_resume_and_reload_rollback(void) {
    char text[30720];
    for (size_t i = 0; i < sizeof(text); i += 3u) memcpy(text + i, "山", 3u);
    ikc_build_meta_t meta = { .chapter_uid = 45u, .text = text, .text_size = sizeof(text) };
    test_ikc_fixture_t fx;
    CHECK(build_ikc_fixture(&fx, &meta, NULL));
    download_t d = { .reader = fx.reader, .status = IKB_ERR_NOT_FOUND };
    rd_source_t src = { download_count, download_meta, download_open, download_close, &d };
    rd_builtin_font_t bf;
    rd_font_t font;
    rd_builtin_font_init(&bf, &font);
    heap_meter_t meter = { .limit = SIZE_MAX };
    ikb_alloc_t alloc = { meter_alloc, meter_free, &meter };
    rd_session_cfg_t cfg;
    rd_session_cfg_default(&cfg);
    cfg.font = &font;
    cfg.source = &src;
    cfg.alloc = &alloc;

    rd_session_t s;
    rd_position_t target = {45u, 15000u}, saved;
    rd_page_info_t info;
    CHECK(rd_session_open(&s, &cfg, &target) == IKB_OK);
    CHECK(rd_session_reload_chapter(&s) == IKB_OK); /* still downloading */
    CHECK(rd_session_get_position(&s, &saved) == IKB_OK);
    CHECK(saved.chapter_uid == 45u && saved.text_offset == target.text_offset);
    d.status = IKB_ERR_IO;
    CHECK(rd_session_reload_chapter(&s) == IKB_ERR_IO);
    CHECK(rd_session_get_page_info(&s, &info) == IKB_OK && info.missing_chapter);
    d.status = IKB_OK;
    CHECK(rd_session_reload_chapter(&s) == IKB_OK);
    CHECK(rd_session_get_page_info(&s, &info) == IKB_OK && !info.missing_chapter);
    CHECK(info.page_index == 10u && info.text_offset == 14484u);
    CHECK(info.book_total_bytes == sizeof(text));
    CHECK(rd_session_get_position(&s, &saved) == IKB_OK && saved.text_offset == info.text_offset);
    const rd_item_t *items = rd_session_current_layout(&s)->items;
    size_t stable = meter.live;
    /* Open failure, disappeared cache and failure after opening the new
     * reader must all leave the original chapter usable and retryable. */
    const ikb_err_t errors[] = { IKB_ERR_IO, IKB_ERR_NOT_FOUND, IKB_ERR_NOMEM };
    for (size_t i = 0; i < 3u; i++) {
        d.status = errors[i] == IKB_ERR_NOMEM ? IKB_OK : errors[i];
        meter.limit = stable + sizeof(text); /* text fits, layout cannot */
        CHECK(rd_session_reload_chapter(&s) == errors[i]);
        CHECK(meter.live == stable && d.opened == d.closed + 1u);
        CHECK(rd_session_current_layout(&s)->items == items);
        CHECK(rd_session_get_page_info(&s, &info) == IKB_OK);
        CHECK(info.chapter_uid == 45u && info.text_offset == saved.text_offset);
    }
    meter.limit = SIZE_MAX;
    CHECK(rd_session_reload_chapter(&s) == IKB_OK);
    CHECK(rd_session_current_layout(&s)->view == &s.cur.view);
    CHECK(rd_session_next_page(&s) == IKB_OK);
    rd_session_close(&s);

    d.status = IKB_ERR_NOT_FOUND;
    CHECK(rd_session_open(&s, &cfg, NULL) == IKB_OK);
    CHECK(rd_session_goto_position(&s, &target) == IKB_OK);
    CHECK(rd_session_set_font_size(&s, 32u) == IKB_OK);
    d.status = IKB_OK;
    CHECK(rd_session_reload_chapter(&s) == IKB_OK);
    CHECK(rd_session_get_page_info(&s, &info) == IKB_OK);
    CHECK(info.text_offset <= target.text_offset && target.text_offset < info.text_end_offset);
    rd_session_close(&s);
    CHECK(meter.live == 0u && d.opened == d.closed);
    free_ikc_fixture(&fx);
}

typedef struct {
    ikb_io_t io;
    uint64_t start, end;
    uint32_t reads;
} index_meter_t;

static ikb_err_t count_index_reads(void *ctx, uint64_t off, void *buf, size_t n) {
    index_meter_t *m = (index_meter_t *)ctx;
    if (off >= m->start && off < m->end) m->reads++;
    return m->io.read_at(m->io.ctx, off, buf, n);
}

static ikb_err_t index_meter_size(void *ctx, uint64_t *out) {
    index_meter_t *m = (index_meter_t *)ctx;
    return m->io.get_size(m->io.ctx, out);
}

static void test_single_index_scan(void) {
    enum { COUNT = 1000 };
    ikc_build_meta_t meta = { .chapter_uid = 17u, .text = "abc", .text_size = 3u };
    test_ikc_fixture_t fx;
    CHECK(build_ikc_fixture(&fx, &meta, NULL));
    ikb_grow_io_t data;
    ikb_io_t io;
    ikb_grow_io_init(&data, false, &io);
    ikb_merger_t merger;
    CHECK(ikb_merge_begin(&merger, &io, NULL, NULL, NULL, 0u, COUNT, ikb_stdio_alloc_ptr()) == IKB_OK);
    CHECK(ikb_merge_add_ikc(&merger, &fx.ro_io, false) == IKB_OK);
    for (uint32_t i = 1; i < COUNT; i++) {
        CHECK(ikb_merge_add_missing(&merger, 17u + i, 5u) == IKB_OK);
    }
    CHECK(ikb_merge_finish(&merger) == IKB_OK);
    ikb_reader_t book;
    CHECK(ikb_open(&book, &io, NULL) == IKB_OK);
    index_meter_t reads = { io, book.hdr.index_offset, book.hdr.index_offset + book.hdr.index_size, 0u };
    book.io = (ikb_io_t){ .ctx = &reads, .read_at = count_index_reads, .get_size = index_meter_size };
    rd_builtin_font_t bf;
    rd_font_t font;
    rd_builtin_font_init(&bf, &font);
    heap_meter_t heap = { .limit = SIZE_MAX };
    ikb_alloc_t alloc = { meter_alloc, meter_free, &heap };
    rd_source_t src;
    rd_ikb_source_t st;
    rd_session_cfg_t cfg;
    rd_session_cfg_default(&cfg);
    cfg.font = &font;
    cfg.alloc = &alloc;
    cfg.source = &src;
    for (unsigned cached = 0u; cached <= 1u; cached++) {
        reads.reads = 0u;
        CHECK(rd_source_from_ikb(&st, &book, cached ? &alloc : NULL, &src) == IKB_OK);
        CHECK(reads.reads > 0u && reads.reads <= COUNT / 8u && st.total_bytes == 4998u);
        size_t source_bytes = heap.live;
        rd_session_t a, b;
        CHECK(rd_session_open(&a, &cfg, NULL) == IKB_OK);
        CHECK(reads.reads <= (cached ? 126u : 251u));
        CHECK((a.prefix_bytes == st.prefix_bytes) == (cached != 0u));
        CHECK((a.chapter_uids == st.chapter_uids) == (cached != 0u));
        rd_position_t last = { 1016u, 0u };
        CHECK(rd_session_open(&b, &cfg, &last) == IKB_OK);
        CHECK(reads.reads <= (cached ? 127u : 377u));
        rd_session_close(&a);
        rd_page_info_t info;
        CHECK(rd_session_get_page_info(&b, &info) == IKB_OK);
        CHECK(info.chapter_index == 999u && info.missing_chapter && info.chapter_uid == 1016u);
        CHECK(info.book_done_bytes == 4993u && info.book_total_bytes == 4998u);
        CHECK(rd_session_prev_page(&b) == IKB_OK);
        rd_session_close(&b);
        CHECK(heap.live == source_bytes);
        rd_source_ikb_free(&st);
        CHECK(heap.live == 0u);
    }
    heap.limit = (COUNT + 1u) * sizeof(uint64_t); /* only the first allocation fits */
    CHECK(rd_source_from_ikb(&st, &book, &alloc, &src) == IKB_ERR_NOMEM);
    CHECK(heap.live == 0u && src.ctx == NULL);
    heap.limit = SIZE_MAX;
    book.hdr.index_crc32 ^= 1u;
    CHECK(rd_source_from_ikb(&st, &book, &alloc, &src) == IKB_ERR_CRC);
    CHECK(heap.live == 0u && src.ctx == NULL);
    ikb_grow_io_free(&data);
    free_ikc_fixture(&fx);
}

int main(void) {
    printf("Running test_reader...\n");
    RUN_TEST(test_kinsoku_quotes_dashes_and_hang);
    RUN_TEST(test_western_wrap_and_soft_hyphen);
    RUN_TEST(test_cjk_latin_gap_justify_and_lone_char);
    RUN_TEST(test_spans_headings_quotes_code_and_footnotes);
    RUN_TEST(test_images_inline_fullpage_fault_and_antimoire);
    RUN_TEST(test_text_verbatim_rules);
    RUN_TEST(test_session_navigation_missing_and_10step_zoom);
    RUN_TEST(test_line_cursor_boundaries);
    RUN_TEST(test_long_paragraph_layout_budget);
    RUN_TEST(test_resume_and_reload_rollback);
    RUN_TEST(test_single_index_scan);
    RUN_TEST(test_golden_pgm_and_cli);
    RUN_TEST(test_optional_misans_ttf);

    printf("test_reader summary: %d/%d passed\n",
           g_tests_run - g_tests_failed, g_tests_run);
    return (g_tests_failed == 0) ? 0 : 1;
}
