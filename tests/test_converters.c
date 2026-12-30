#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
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

#ifndef MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES 1
#endif
#include "miniz.h"
#include "stb_image_write.h"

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
 * Subprocess & Disk Helpers
 * ------------------------------------------------------------------------- */
static int run_cmd_argv(char *const argv[], const char *sde_env) {
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        if (sde_env != NULL) {
            if (sde_env[0] == '\0') {
                unsetenv("SOURCE_DATE_EPOCH");
            } else {
                setenv("SOURCE_DATE_EPOCH", sde_env, 1);
            }
        } else {
            unsetenv("SOURCE_DATE_EPOCH");
        }
        execv(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        return -1;
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return -1;
}

static bool run_inspect_verify(const char *ikb_path) {
    pid_t pid = fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            (void)dup2(devnull, STDOUT_FILENO);
            close(devnull);
        }
        char *const argv[] = {
            (char *)IKB_INSPECT_BIN,
            (char *)ikb_path,
            (char *)"--verify",
            NULL
        };
        execv(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool make_temp_test_dir(const char *tag, char *out_dir, size_t cap) {
    static unsigned s_seq = 0u;
    int n = snprintf(out_dir, cap, "/tmp/ikb_%s_%ld_%u", tag, (long)getpid(), ++s_seq);
    if (n <= 0 || (size_t)n >= cap) {
        return false;
    }
    if (mkdir(out_dir, 0700) != 0 && errno != EEXIST) {
        return false;
    }
    return true;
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

static bool write_disk_file(const char *path, const void *data, size_t len) {
    return ikb_atomic_write_buf(path, data, len) == IKB_OK;
}

/* -------------------------------------------------------------------------
 * Metadata & TOC Inspection Collectors
 * ------------------------------------------------------------------------- */
typedef struct {
    char     title[256];
    char     authors[4][128];
    uint32_t author_count;
    char     lang[64];
    char     book_id[128];
    char     publisher[128];
    char     description[256];
    char     generator[128];
    bool     has_created_at;
    uint64_t created_at;
} collected_meta_t;

static void copy_slice_cstr(char *dst, size_t cap, const uint8_t *src, uint16_t len) {
    size_t n = ((size_t)len < cap - 1u) ? (size_t)len : (cap - 1u);
    if (n > 0u) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

static bool collect_meta_cb(uint16_t tag, const uint8_t *val, uint16_t slice_len,
                            uint16_t total_len, bool truncated, void *ctx) {
    (void)total_len;
    (void)truncated;
    collected_meta_t *m = (collected_meta_t *)ctx;
    switch (tag) {
        case IKB_META_TITLE:
            copy_slice_cstr(m->title, sizeof(m->title), val, slice_len);
            break;
        case IKB_META_AUTHOR:
            if (m->author_count < 4u) {
                copy_slice_cstr(m->authors[m->author_count], sizeof(m->authors[0]), val, slice_len);
            }
            m->author_count++;
            break;
        case IKB_META_LANG:
            copy_slice_cstr(m->lang, sizeof(m->lang), val, slice_len);
            break;
        case IKB_META_BOOK_ID:
            copy_slice_cstr(m->book_id, sizeof(m->book_id), val, slice_len);
            break;
        case IKB_META_PUBLISHER:
            copy_slice_cstr(m->publisher, sizeof(m->publisher), val, slice_len);
            break;
        case IKB_META_DESCRIPTION:
            copy_slice_cstr(m->description, sizeof(m->description), val, slice_len);
            break;
        case IKB_META_GENERATOR:
            copy_slice_cstr(m->generator, sizeof(m->generator), val, slice_len);
            break;
        case IKB_META_CREATED_AT:
            if (slice_len == 8u) {
                m->has_created_at = true;
                m->created_at = (uint64_t)val[0]
                              | ((uint64_t)val[1] << 8)
                              | ((uint64_t)val[2] << 16)
                              | ((uint64_t)val[3] << 24)
                              | ((uint64_t)val[4] << 32)
                              | ((uint64_t)val[5] << 40)
                              | ((uint64_t)val[6] << 48)
                              | ((uint64_t)val[7] << 56);
            }
            break;
        default:
            break;
    }
    return true;
}

typedef struct {
    ikb_toc_entry_t entries[32];
    char            titles[32][128];
    uint32_t        count;
} collected_toc_t;

static bool collect_toc_cb(uint32_t toc_index, const ikb_toc_entry_t *entry,
                           const char *title, uint16_t slice_len, bool truncated, void *ctx) {
    (void)truncated;
    collected_toc_t *t = (collected_toc_t *)ctx;
    if (toc_index < 32u) {
        t->entries[toc_index] = *entry;
        copy_slice_cstr(t->titles[toc_index], sizeof(t->titles[0]), (const uint8_t *)title, slice_len);
        if (toc_index + 1u > t->count) {
            t->count = toc_index + 1u;
        }
    }
    return true;
}

/* -------------------------------------------------------------------------
 * Test 1: txt2ikb Multi-Volume/Chapter CN+EN, Normalization, Determinism, SDE
 * ------------------------------------------------------------------------- */
static void test_txt2ikb_multivol_and_determinism(void) {
    char tmp_dir[256];
    CHECK(make_temp_test_dir("txt", tmp_dir, sizeof(tmp_dir)));

    char txt_path[512], ikb1_path[512], ikb2_path[512], ikb_sde_path[512];
    (void)snprintf(txt_path, sizeof(txt_path), "%s/novel.txt", tmp_dir);
    (void)snprintf(ikb1_path, sizeof(ikb1_path), "%s/out1.ikb", tmp_dir);
    (void)snprintf(ikb2_path, sizeof(ikb2_path), "%s/out2.ikb", tmp_dir);
    (void)snprintf(ikb_sde_path, sizeof(ikb_sde_path), "%s/out_sde.ikb", tmp_dir);

    /* Includes UTF-8 BOM, \r\n + \r, \t, source U+FFFC (stripped), U+200B (stripped),
     * preserved U+00AD + U+2028 + U+200D, blank-line collapsing, false-positive guard sentences,
     * Chinese volumes/chapters/sections/specials, and English Part/Chapter/Epilogue! */
    const char *sample_txt =
        "\xEF\xBB\xBF"
        "序章 墨水之源\r\n"
        "\r\n"
        "　　前言不搭后语的普通句子不应被误判。\t这里有制表符、源占位符\xEF\xBF\xBC与零宽\xE2\x80\x8B字符。\r\n"
        "\r\n"
        "\r\n"
        "保留软连字符 e\xC2\xADink、零宽连字\xE2\x80\x8D以及段内软换行\xE2\x80\xA8第二行诗句。\r"
        "\r\n"
        "第一卷 初入江湖\r\n"
        "\r\n"
        "第一章 风雪夜归人\r\n"
        "第一次见到他的时候，天下着大雨。第三部电影终于上映了。第二节课铃声响了。\r\n"
        "\r\n"
        "第一节 寒夜客栈\r\n"
        "客栈里的灯火在风雪中摇曳，重复文本用于触发 LZ4 压缩验证。客栈里的灯火在风雪中摇曳，重复文本用于触发 LZ4 压缩验证。\r\n"
        "\r\n"
        "Part II: Across the Sea\r\n"
        "\r\n"
        "Chapter 1: The Harbor\r\n"
        "Part of the problem was weather. Book a cabin before midnight.\r\n"
        "\r\n"
        "番外 故人重逢\r\n"
        "多年以后，他们在江南重逢。\r\n"
        "\r\n"
        "Epilogue\r\n"
        "The final horizon was calm.\r\n\r\n";

    CHECK(write_disk_file(txt_path, sample_txt, strlen(sample_txt)));

    char *const argv1[] = {
        (char *)IKB_TXT2IKB_BIN,
        txt_path,
        (char *)"-o", ikb1_path,
        (char *)"--title", (char *)"江湖墨水录",
        (char *)"--author", (char *)"甲作者",
        (char *)"--author", (char *)"乙作者",
        (char *)"--lang", (char *)"zh-CN",
        (char *)"--book-id", (char *)"urn:uuid:txt-001",
        NULL
    };
    char *const argv2[] = {
        (char *)IKB_TXT2IKB_BIN,
        txt_path,
        (char *)"-o", ikb2_path,
        (char *)"--title", (char *)"江湖墨水录",
        (char *)"--author", (char *)"甲作者",
        (char *)"--author", (char *)"乙作者",
        (char *)"--lang", (char *)"zh-CN",
        (char *)"--book-id", (char *)"urn:uuid:txt-001",
        NULL
    };

    CHECK(run_cmd_argv(argv1, "") == 0);
    CHECK(run_cmd_argv(argv2, "") == 0);

    /* Verify twice-run byte-for-byte identical output */
    size_t sz1 = 0u, sz2 = 0u;
    uint8_t *b1 = read_disk_file(ikb1_path, &sz1);
    uint8_t *b2 = read_disk_file(ikb2_path, &sz2);
    CHECK(b1 != NULL && b2 != NULL);
    CHECK(sz1 == sz2 && sz1 > IKB_HEADER_SIZE);
    CHECK(memcmp(b1, b2, sz1) == 0);
    free(b1);
    free(b2);

    /* Verify 100% CLI interoperability with ikb-inspect --verify */
    CHECK(run_inspect_verify(ikb1_path));

    /* Deep programmatic verification via libikb */
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_stdio_file_t st;
    ikb_io_t io;
    CHECK(ikb_stdio_open_read(&st, ikb1_path, &io) == IKB_OK);

    ikb_reader_t br;
    CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
    CHECK((br.hdr.flags & IKB_FLAG_HAS_TOC) != 0u);
    CHECK((br.hdr.flags & IKB_FLAG_HAS_COVER) == 0u);
    CHECK(br.hdr.chapter_count == 7u);
    CHECK(br.hdr.toc_count == 8u);
    CHECK(ikb_verify_index_uids(&br, alloc) == IKB_OK);

    collected_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    CHECK(ikb_read_meta(&br, alloc, collect_meta_cb, &meta) == IKB_OK);
    CHECK(strcmp(meta.title, "江湖墨水录") == 0);
    CHECK(meta.author_count == 2u);
    CHECK(strcmp(meta.authors[0], "甲作者") == 0);
    CHECK(strcmp(meta.authors[1], "乙作者") == 0);
    CHECK(strcmp(meta.lang, "zh-CN") == 0);
    CHECK(strcmp(meta.book_id, "urn:uuid:txt-001") == 0);
    CHECK(strcmp(meta.generator, "txt2ikb/1.0") == 0);
    CHECK(!meta.has_created_at); /* omitted by default! */

    collected_toc_t toc;
    memset(&toc, 0, sizeof(toc));
    CHECK(ikb_read_toc(&br, alloc, collect_toc_cb, &toc) == IKB_OK);
    CHECK(toc.count == 8u);
    /* Verify §5.5 normalized TOC levels: first == 0, step <= 1 */
    CHECK(toc.entries[0].level == 0u);
    for (uint32_t i = 1u; i < toc.count; i++) {
        CHECK(toc.entries[i].level <= (uint8_t)(toc.entries[i - 1u].level + 1u));
    }
    /* First volume ("第一卷 初入江湖") = level 0; "第一章" = level 1; intra-chapter "第一节" = level 2 with offset > 0! */
    CHECK(strcmp(toc.titles[1], "第一卷 初入江湖") == 0 && toc.entries[1].level == 0u);
    CHECK(strcmp(toc.titles[2], "第一章 风雪夜归人") == 0 && toc.entries[2].level == 1u);
    CHECK(strcmp(toc.titles[3], "第一节 寒夜客栈") == 0 && toc.entries[3].level == 2u);
    CHECK(toc.entries[3].chapter_index == toc.entries[2].chapter_index);
    CHECK(toc.entries[3].text_offset > 0u);

    /* Inspect every chapter view, verifying normalization & heading spans */
    for (uint32_t c = 0u; c < br.hdr.chapter_count; c++) {
        ikc_reader_t cr;
        CHECK(ikb_open_chapter(&br, c, &cr) == IKB_OK);
        void *owner = NULL;
        ikc_chapter_view_t view;
        CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_OK);
        CHECK(view.text_size > 0u);
        CHECK(view.text[view.text_size - 1u] != '\n');
        CHECK(view.span_count >= 1u);

        ikb_span_t sp0;
        CHECK(ikc_view_span(&view, 0u, &sp0) == IKB_OK);
        CHECK(sp0.kind == IKB_SPAN_HEADING && sp0.text_offset == 0u);

        if (c == 0u) {
            /* Verify U+FFFC & U+200B stripped, '\t' -> ' ', U+00AD + U+2028 + U+200D preserved, blank lines collapsed */
            char *txt_z = (char *)malloc((size_t)view.text_size + 1u);
            CHECK(txt_z != NULL);
            memcpy(txt_z, view.text, view.text_size);
            txt_z[view.text_size] = '\0';
            CHECK(strstr(txt_z, "\xEF\xBF\xBC") == NULL);
            CHECK(strstr(txt_z, "\xE2\x80\x8B") == NULL);
            CHECK(strstr(txt_z, "\t") == NULL);
            CHECK(strstr(txt_z, "\n\n") == NULL);
            CHECK(strstr(txt_z, "e\xC2\xADink") != NULL);
            CHECK(strstr(txt_z, "\xE2\x80\x8D") != NULL);
            CHECK(strstr(txt_z, "\xE2\x80\xA8") != NULL);
            free(txt_z);
        } else if (c == 2u) {
            /* Chapter "第一章" + intra-chapter "第一节": verify LZ4_RAW compression kicked in */
            CHECK(cr.hdr.text_codec == IKB_CODEC_LZ4_RAW);
            CHECK(cr.hdr.text_disk_size < cr.hdr.text_raw_size);
            CHECK(view.span_count == 2u);
            ikb_span_t sp1;
            CHECK(ikc_view_span(&view, 1u, &sp1) == IKB_OK);
            CHECK(sp1.kind == IKB_SPAN_HEADING && sp1.arg == 3u);
            CHECK(sp1.text_offset == toc.entries[3].text_offset);
        }
        alloc->free(alloc->ctx, owner);
    }
    ikb_stdio_close(&st);

    /* Test SOURCE_DATE_EPOCH priority over --timestamp */
    char *const argv_sde[] = {
        (char *)IKB_TXT2IKB_BIN,
        txt_path,
        (char *)"-o", ikb_sde_path,
        (char *)"--timestamp", (char *)"1111111111",
        NULL
    };
    CHECK(run_cmd_argv(argv_sde, "1767000000") == 0);
    CHECK(run_inspect_verify(ikb_sde_path));
    CHECK(ikb_stdio_open_read(&st, ikb_sde_path, &io) == IKB_OK);
    CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
    memset(&meta, 0, sizeof(meta));
    CHECK(ikb_read_meta(&br, alloc, collect_meta_cb, &meta) == IKB_OK);
    CHECK(meta.has_created_at && meta.created_at == 1767000000ull);
    ikb_stdio_close(&st);

    /* Verify --raw-text, --keep-blank-lines, --timestamp, empty file, and invalid UTF-8 rejection */
    char ikb_raw_path[512], empty_txt_path[512], empty_ikb_path[512], bad_txt_path[512], bad_ikb_path[512];
    (void)snprintf(ikb_raw_path, sizeof(ikb_raw_path), "%s/raw_keep.ikb", tmp_dir);
    (void)snprintf(empty_txt_path, sizeof(empty_txt_path), "%s/empty.txt", tmp_dir);
    (void)snprintf(empty_ikb_path, sizeof(empty_ikb_path), "%s/empty.ikb", tmp_dir);
    (void)snprintf(bad_txt_path, sizeof(bad_txt_path), "%s/bad.txt", tmp_dir);
    (void)snprintf(bad_ikb_path, sizeof(bad_ikb_path), "%s/bad.ikb", tmp_dir);

    char *const argv_raw[] = {
        (char *)IKB_TXT2IKB_BIN,
        txt_path,
        (char *)"-o", ikb_raw_path,
        (char *)"--raw-text",
        (char *)"--keep-blank-lines",
        (char *)"--timestamp", (char *)"1700000123",
        NULL
    };
    CHECK(run_cmd_argv(argv_raw, "") == 0);
    CHECK(run_inspect_verify(ikb_raw_path));
    CHECK(ikb_stdio_open_read(&st, ikb_raw_path, &io) == IKB_OK);
    CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
    memset(&meta, 0, sizeof(meta));
    CHECK(ikb_read_meta(&br, alloc, collect_meta_cb, &meta) == IKB_OK);
    CHECK(meta.has_created_at && meta.created_at == 1700000123ull);
    {
        ikc_reader_t cr;
        CHECK(ikb_open_chapter(&br, 0u, &cr) == IKB_OK);
        CHECK(cr.hdr.text_codec == IKB_CODEC_RAW);
        void *owner = NULL;
        ikc_chapter_view_t view;
        CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_OK);
        char *txt_z = (char *)malloc((size_t)view.text_size + 1u);
        CHECK(txt_z != NULL);
        memcpy(txt_z, view.text, view.text_size);
        txt_z[view.text_size] = '\0';
        CHECK(strstr(txt_z, "\n\n") != NULL); /* blank lines preserved! */
        free(txt_z);
        alloc->free(alloc->ctx, owner);
    }
    ikb_stdio_close(&st);

    /* Empty whitespace-only TXT still produces a valid 1-chapter .ikb */
    CHECK(write_disk_file(empty_txt_path, "   \r\n\t\n  ", 9u));
    char *const argv_empty[] = { (char *)IKB_TXT2IKB_BIN, empty_txt_path, (char *)"-o", empty_ikb_path, NULL };
    CHECK(run_cmd_argv(argv_empty, "") == 0);
    CHECK(run_inspect_verify(empty_ikb_path));

    /* Invalid UTF-8 bytes cleanly rejected with non-zero exit code (even under --encoding auto & utf8) */
    const uint8_t bad_utf8[] = { 'A', 'B', 0xFFu, 0xFEu, '\n' };
    CHECK(write_disk_file(bad_txt_path, bad_utf8, sizeof(bad_utf8)));
    char *const argv_bad[] = { (char *)IKB_TXT2IKB_BIN, bad_txt_path, (char *)"-o", bad_ikb_path, NULL };
    CHECK(run_cmd_argv(argv_bad, "") != 0);

    /* Real-world heading heuristics regression:
     * - Long no-sep headings (>60B) & trailing '。' & titles starting with 内/外/中
     * - Dialogue false positive "第一回，全军覆没。" rejected
     * - UTF-16LE BOM pure-C decode & optional GB18030 auto-transcode via iconv */
    {
        char h_txt[512], h_ikb[512], u16_txt[512], u16_ikb[512];
        (void)snprintf(h_txt, sizeof(h_txt), "%s/heuristics.txt", tmp_dir);
        (void)snprintf(h_ikb, sizeof(h_ikb), "%s/heuristics.ikb", tmp_dir);
        (void)snprintf(u16_txt, sizeof(u16_txt), "%s/utf16le.txt", tmp_dir);
        (void)snprintf(u16_ikb, sizeof(u16_ikb), "%s/utf16le.ikb", tmp_dir);

        const char *htext =
            "第295章外地人不容易\n"
            "第一回，全军覆没。\n"
            "第628章直到失去的时候才知道珍惜。\n"
            "第998章内鬼\n"
            "第248章既然你这么诚心地问了，我就大发慈悲地告诉你\n"
            "正文段落。\n"
            "第2160章中央车站\n"
            "到达车站。\n";
        CHECK(write_disk_file(h_txt, htext, strlen(htext)));
        char *const argv_h[] = { (char *)IKB_TXT2IKB_BIN, h_txt, (char *)"-o", h_ikb, NULL };
        CHECK(run_cmd_argv(argv_h, "") == 0);
        CHECK(run_inspect_verify(h_ikb));

        CHECK(ikb_stdio_open_read(&st, h_ikb, &io) == IKB_OK);
        CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
        CHECK(br.hdr.chapter_count == 5u);
        CHECK(br.hdr.toc_count == 5u);
        collected_toc_t htoc;
        memset(&htoc, 0, sizeof(htoc));
        CHECK(ikb_read_toc(&br, alloc, collect_toc_cb, &htoc) == IKB_OK);
        CHECK(strcmp(htoc.titles[0], "第295章外地人不容易") == 0);
        CHECK(strcmp(htoc.titles[1], "第628章直到失去的时候才知道珍惜。") == 0);
        CHECK(strcmp(htoc.titles[2], "第998章内鬼") == 0);
        CHECK(strcmp(htoc.titles[3], "第248章既然你这么诚心地问了，我就大发慈悲地告诉你") == 0);
        CHECK(strcmp(htoc.titles[4], "第2160章中央车站") == 0);
        ikb_stdio_close(&st);

        /* UTF-16LE BOM pure-C decoding ("第一章\n正文") */
        const uint8_t u16_bytes[] = {
            0xFFu, 0xFEu,
            0x2Cu, 0x7Bu, /* 第 */ 0x00u, 0x4Eu, /* 一 */ 0xE0u, 0x7Au, /* 章 */
            0x0Au, 0x00u, /* \n */
            0x63u, 0x6Bu, /* 正 */ 0x87u, 0x65u  /* 文 */
        };
        CHECK(write_disk_file(u16_txt, u16_bytes, sizeof(u16_bytes)));
        char *const argv_u16[] = { (char *)IKB_TXT2IKB_BIN, u16_txt, (char *)"-o", u16_ikb, NULL };
        CHECK(run_cmd_argv(argv_u16, "") == 0);
        CHECK(run_inspect_verify(u16_ikb));
        CHECK(ikb_stdio_open_read(&st, u16_ikb, &io) == IKB_OK);
        CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
        CHECK(br.hdr.chapter_count == 1u && br.hdr.toc_count == 1u);
        ikb_stdio_close(&st);
        remove(h_txt);
        remove(h_ikb);
        remove(u16_txt);
        remove(u16_ikb);

#ifdef IKB_HAVE_ICONV
        /* GB18030 auto-transcode ("第一章 测试\n你好") */
        char gb_txt[512], gb_ikb[512];
        (void)snprintf(gb_txt, sizeof(gb_txt), "%s/gb18030.txt", tmp_dir);
        (void)snprintf(gb_ikb, sizeof(gb_ikb), "%s/gb18030.ikb", tmp_dir);
        const uint8_t gb_bytes[] = {
            0xB5u, 0xDAu, /* 第 */ 0xD2u, 0xBBu, /* 一 */ 0xD5u, 0xC2u, /* 章 */
            0x20u,        /* space */ 0xB2u, 0xE2u, /* 测 */ 0xCAu, 0xD4u, /* 试 */
            0x0Du, 0x0Au, /* \r\n */
            0xC4u, 0xE3u, /* 你 */ 0xBAu, 0xC3u  /* 好 */
        };
        CHECK(write_disk_file(gb_txt, gb_bytes, sizeof(gb_bytes)));
        char *const argv_gb[] = { (char *)IKB_TXT2IKB_BIN, gb_txt, (char *)"-o", gb_ikb, NULL };
        CHECK(run_cmd_argv(argv_gb, "") == 0);
        CHECK(run_inspect_verify(gb_ikb));
        CHECK(ikb_stdio_open_read(&st, gb_ikb, &io) == IKB_OK);
        CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
        CHECK(br.hdr.chapter_count == 1u && br.hdr.toc_count == 1u);
        memset(&htoc, 0, sizeof(htoc));
        CHECK(ikb_read_toc(&br, alloc, collect_toc_cb, &htoc) == IKB_OK);
        CHECK(strcmp(htoc.titles[0], "第一章 测试") == 0);
        ikb_stdio_close(&st);
        remove(gb_txt);
        remove(gb_ikb);
#endif
    }

    remove(ikb_raw_path);
    remove(empty_txt_path);
    remove(empty_ikb_path);
    remove(bad_txt_path);
    remove(bad_ikb_path);
    remove(txt_path);
    remove(ikb1_path);
    remove(ikb2_path);
    remove(ikb_sde_path);
    rmdir(tmp_dir);
}

/* -------------------------------------------------------------------------
 * Test 2: txt2ikb Plain No-TOC TXT & --max-chapter-bytes Paragraph Splitting
 * ------------------------------------------------------------------------- */
static void test_txt2ikb_plain_notoc_and_splitting(void) {
    char tmp_dir[256];
    CHECK(make_temp_test_dir("split", tmp_dir, sizeof(tmp_dir)));

    char txt_path[512], ikb_path[512];
    (void)snprintf(txt_path, sizeof(txt_path), "%s/plain.txt", tmp_dir);
    (void)snprintf(ikb_path, sizeof(ikb_path), "%s/plain.ikb", tmp_dir);

    /* 6 paragraphs of multi-byte CJK text (no headings anywhere), 126 B each -> 761 B total.
     * With --max-chapter-bytes 260, each chapter holds 2 paragraphs (253 B <= 260 B) -> 3 chapters! */
    const char *p = "这是一段没有任何章节标题的纯中文散文段落，用于验证按段落边界安全拆分超长无目录文本。";
    char full_txt[2048];
    int n = snprintf(full_txt, sizeof(full_txt), "%s\n\n%s\n\n%s\n\n%s\n\n%s\n\n%s\n",
                     p, p, p, p, p, p);
    CHECK(n > 0 && (size_t)n < sizeof(full_txt));
    CHECK(write_disk_file(txt_path, full_txt, (size_t)n));

    char *const argv[] = {
        (char *)IKB_TXT2IKB_BIN,
        txt_path,
        (char *)"-o", ikb_path,
        (char *)"--max-chapter-bytes", (char *)"260",
        NULL
    };
    CHECK(run_cmd_argv(argv, "") == 0);
    CHECK(run_inspect_verify(ikb_path));

    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_stdio_file_t st;
    ikb_io_t io;
    CHECK(ikb_stdio_open_read(&st, ikb_path, &io) == IKB_OK);

    ikb_reader_t br;
    CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
    CHECK(br.hdr.toc_count == 0u);
    CHECK((br.hdr.flags & IKB_FLAG_HAS_TOC) == 0u);
    CHECK(br.hdr.chapter_count == 3u);
    CHECK(ikb_verify_index_uids(&br, alloc) == IKB_OK);

    size_t p_len = strlen(p);
    for (uint32_t c = 0u; c < br.hdr.chapter_count; c++) {
        ikc_reader_t cr;
        CHECK(ikb_open_chapter(&br, c, &cr) == IKB_OK);
        void *owner = NULL;
        ikc_chapter_view_t view;
        CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_OK);
        CHECK(view.text_size <= 260u);
        CHECK(view.text_size == (uint32_t)(p_len * 2u + 1u));
        CHECK(view.span_count == 0u);
        CHECK(memcmp(view.text, p, p_len) == 0);
        CHECK(view.text[p_len] == '\n');
        CHECK(memcmp(view.text + p_len + 1u, p, p_len) == 0);
        alloc->free(alloc->ctx, owner);
    }
    ikb_stdio_close(&st);

    remove(txt_path);
    remove(ikb_path);
    rmdir(tmp_dir);
}

static void test_txt2ikb_single_long_paragraph(void) {
    char tmp_dir[256], txt_path[512], ikb_path[512];
    CHECK(make_temp_test_dir("longpara", tmp_dir, sizeof(tmp_dir)));
    (void)snprintf(txt_path, sizeof(txt_path), "%s/input.txt", tmp_dir);
    (void)snprintf(ikb_path, sizeof(ikb_path), "%s/output.ikb", tmp_dir);
    const char *text = "山水𠮷abc江河𠮷中文";
    CHECK(write_disk_file(txt_path, text, strlen(text)));
    char *args[] = { (char *)IKB_TXT2IKB_BIN, txt_path, (char *)"-o", ikb_path,
                     (char *)"--max-chapter-bytes", (char *)"8", NULL };
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    for (unsigned pass = 0u; pass < 2u; pass++) {
        if (pass == 1u) args[5] = (char *)"0";
        CHECK(run_cmd_argv(args, "") == 0);
        CHECK(run_inspect_verify(ikb_path));
        ikb_stdio_file_t st;
        ikb_io_t io;
        ikb_reader_t book;
        CHECK(ikb_stdio_open_read(&st, ikb_path, &io) == IKB_OK);
        CHECK(ikb_open(&book, &io, NULL) == IKB_OK);
        CHECK(pass == 0u ? book.hdr.chapter_count > 1u : book.hdr.chapter_count == 1u);
        size_t pos = 0u;
        for (uint32_t i = 0u; i < book.hdr.chapter_count; i++) {
            ikc_reader_t ch;
            ikc_chapter_view_t view;
            void *owner = NULL;
            CHECK(ikb_open_chapter(&book, i, &ch) == IKB_OK);
            CHECK(ikc_load_meta_and_text(&ch, alloc, alloc, &owner, &view) == IKB_OK);
            CHECK(view.text_size > 0u && (pass == 1u || view.text_size <= 8u));
            CHECK(view.text_size <= strlen(text) - pos);
            CHECK(memcmp(view.text, text + pos, view.text_size) == 0);
            pos += view.text_size;
            alloc->free(alloc->ctx, owner);
        }
        CHECK(pos == strlen(text));
        ikb_stdio_close(&st);
    }
    args[5] = (char *)"2"; /* cannot fit even the first UTF-8 scalar */
    CHECK(run_cmd_argv(args, "") == 1);
    remove(txt_path);
    remove(ikb_path);
    rmdir(tmp_dir);
}

/* -------------------------------------------------------------------------
 * Programmatic EPUB 3 & EPUB 2 Archive Builders (miniz + PNG + JPEG)
 * ------------------------------------------------------------------------- */
typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} mem_sink_t;

static void stbi_mem_write_cb(void *context, void *data, int size) {
    mem_sink_t *s = (mem_sink_t *)context;
    if (size <= 0) return;
    size_t n = (size_t)size;
    if (s->len + n > s->cap) {
        size_t ncap = (s->cap == 0u) ? 4096u : s->cap * 2u;
        while (ncap < s->len + n) ncap *= 2u;
        uint8_t *nb = (uint8_t *)realloc(s->data, ncap);
        if (nb == NULL) return;
        s->data = nb;
        s->cap  = ncap;
    }
    memcpy(s->data + s->len, data, n);
    s->len += n;
}

/* Build deterministic 800x1000 RGB JPEG cover (> 640w, < 2x downscale -> bilinear -> 640x800) */
static uint8_t *make_test_cover_jpeg(size_t *out_len) {
    const int w = 800, h = 1000;
    uint8_t *rgb = (uint8_t *)malloc((size_t)w * (size_t)h * 3u);
    if (rgb == NULL) return NULL;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t idx = ((size_t)y * (size_t)w + (size_t)x) * 3u;
            rgb[idx + 0u] = (uint8_t)((x * 255) / w);
            rgb[idx + 1u] = (uint8_t)((y * 255) / h);
            rgb[idx + 2u] = (uint8_t)(((x + y) * 127) / (w + h));
        }
    }
    mem_sink_t sink = { NULL, 0u, 0u };
    int ok = stbi_write_jpg_to_func(stbi_mem_write_cb, &sink, w, h, 3, rgb, 85);
    free(rgb);
    if (!ok || sink.data == NULL || sink.len == 0u) {
        free(sink.data);
        return NULL;
    }
    *out_len = sink.len;
    return sink.data;
}

/* Build deterministic 1600x900 RGB PNG block illustration (> 2x downscale -> box filter -> 640x360) */
static uint8_t *make_test_illust_png(size_t *out_len) {
    const int w = 1600, h = 900;
    uint8_t *rgb = (uint8_t *)malloc((size_t)w * (size_t)h * 3u);
    if (rgb == NULL) return NULL;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t idx = ((size_t)y * (size_t)w + (size_t)x) * 3u;
            uint8_t band = ((x / 64 + y / 64) & 1) ? 220u : 40u;
            rgb[idx + 0u] = band;
            rgb[idx + 1u] = band;
            rgb[idx + 2u] = band;
        }
    }
    size_t png_len = 0u;
    void *png = tdefl_write_image_to_png_file_in_memory(rgb, w, h, 3, &png_len);
    free(rgb);
    if (png == NULL || png_len == 0u) {
        free(png);
        return NULL;
    }
    *out_len = png_len;
    return (uint8_t *)png;
}

/* Build deterministic 24x20 RGBA PNG inline icon with alpha=0 transparent border (white composite!) */
static uint8_t *make_test_inline_rgba_png(size_t *out_len) {
    const int w = 24, h = 20;
    uint8_t *rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4u);
    if (rgba == NULL) return NULL;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t idx = ((size_t)y * (size_t)w + (size_t)x) * 4u;
            bool border = (x < 3 || x >= w - 3 || y < 3 || y >= h - 3);
            if (border) {
                /* Black RGB with 0 alpha -> MUST composite onto white (255)! */
                rgba[idx + 0u] = 0u;
                rgba[idx + 1u] = 0u;
                rgba[idx + 2u] = 0u;
                rgba[idx + 3u] = 0u;
            } else {
                /* Pure black opaque center */
                rgba[idx + 0u] = 0u;
                rgba[idx + 1u] = 0u;
                rgba[idx + 2u] = 0u;
                rgba[idx + 3u] = 255u;
            }
        }
    }
    size_t png_len = 0u;
    void *png = tdefl_write_image_to_png_file_in_memory(rgba, w, h, 4, &png_len);
    free(rgba);
    if (png == NULL || png_len == 0u) {
        free(png);
        return NULL;
    }
    *out_len = png_len;
    return (uint8_t *)png;
}

static bool build_rich_test_epub3(const char *epub_path,
                                  size_t *out_cover_jpg_len,
                                  size_t *out_illust_png_len) {
    size_t cover_len = 0u, illust_len = 0u, icon_len = 0u;
    uint8_t *cover_jpg  = make_test_cover_jpeg(&cover_len);
    uint8_t *illust_png = make_test_illust_png(&illust_len);
    uint8_t *icon_png   = make_test_inline_rgba_png(&icon_len);
    if (cover_jpg == NULL || illust_png == NULL || icon_png == NULL) {
        free(cover_jpg);
        free(illust_png);
        free(icon_png);
        return false;
    }
    if (out_cover_jpg_len != NULL)  *out_cover_jpg_len  = cover_len;
    if (out_illust_png_len != NULL) *out_illust_png_len = illust_len;

    const char *mimetype = "application/epub+zip";
    const char *container_xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
        "  <rootfiles>\n"
        "    <rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>\n"
        "  </rootfiles>\n"
        "</container>\n";

    const char *content_opf =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"pub-id\">\n"
        "  <metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
        "    <dc:identifier id=\"pub-id\">urn:uuid:epub3-test-2026</dc:identifier>\n"
        "    <dc:title>墨水屏图文排版全集 &amp; 规范验证</dc:title>\n"
        "    <dc:creator>鲁迅</dc:creator>\n"
        "    <dc:creator>苏轼</dc:creator>\n"
        "    <dc:language>zh-CN</dc:language>\n"
        "    <dc:publisher>InkBook Press</dc:publisher>\n"
        "    <dc:description>纯 C11 电子书格式转换器集成测试样本。</dc:description>\n"
        "  </metadata>\n"
        "  <manifest>\n"
        "    <item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>\n"
        "    <item id=\"cov\" href=\"Images/cover.jpg\" media-type=\"image/jpeg\" properties=\"cover-image\"/>\n"
        "    <item id=\"ill\" href=\"Images/illust.png\" media-type=\"image/png\"/>\n"
        "    <item id=\"ico\" href=\"Images/icon%20alpha.png\" media-type=\"image/png\"/>\n"
        "    <item id=\"empty\" href=\"Text/empty.xhtml\" media-type=\"application/xhtml+xml\"/>\n"
        "    <item id=\"ch1\" href=\"Text/ch1.xhtml\" media-type=\"application/xhtml+xml\"/>\n"
        "    <item id=\"ch2\" href=\"Text/ch2.xhtml\" media-type=\"application/xhtml+xml\"/>\n"
        "  </manifest>\n"
        "  <spine>\n"
        "    <itemref idref=\"nav\" linear=\"no\"/>\n"
        "    <itemref idref=\"empty\"/>\n"
        "    <itemref idref=\"ch1\"/>\n"
        "    <itemref idref=\"ch2\"/>\n"
        "  </spine>\n"
        "</package>\n";

    const char *nav_xhtml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\">\n"
        "<head><title>目录</title></head>\n"
        "<body>\n"
        "  <nav epub:type=\"toc\">\n"
        "    <ol>\n"
        "      <li>\n"
        "        <a href=\"Text/ch1.xhtml\">第一章 语义与实体</a>\n"
        "        <ol>\n"
        "          <li><a href=\"Text/ch1.xhtml#section-anchor\">第二节 锚点与代码</a></li>\n"
        "        </ol>\n"
        "      </li>\n"
        "      <li><a href=\"Text/ch2.xhtml\">第二章 插图与装饰线</a></li>\n"
        "    </ol>\n"
        "  </nav>\n"
        "</body>\n"
        "</html>\n";

    const char *empty_xhtml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\">\n"
        "<head><title>Empty Noise</title><style>body { margin: 0; }</style></head>\n"
        "<body>   \n  <hr/>  \n </body>\n"
        "</html>\n";

    const char *ch1_xhtml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE html [\n"
        "  <!ENTITY dummy \"ignored\">\n"
        "]>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\">\n"
        "<head>\n"
        "  <title>Hidden Head Title</title>\n"
        "  <style>.cls { content: \"hidden css\"; }</style>\n"
        "  <script>if (1 < 2 && 3 > 1) { console.log(\"hidden js\"); }</script>\n"
        "</head>\n"
        "<body>\n"
        "  <h1>第一章 语义与实体 <img class=\"inline s-pic\" src=\"../Images/icon%20alpha.png\" alt=\"透明徽标\"/></h1>\n"
        "  <p>实体解码：&ldquo;&#22696;&#x5C4F;&rdquo;&mdash;&mdash;支持 &amp; &lt; &gt; &quot; &apos; &nbsp; &emsp; &hellip; &middot; &copy; 与 e&shy;ink 软连字符。</p>\n"
        "  <p>行内样式：<b>加粗</b>、<em>斜体</em>、<u>下划线</u>、<del>删除线</del>、<code>inline_fn()</code>、E=mc<sup>2</sup>、H<sub>2</sub>O"
        "<a epub:type=\"noteref\" href=\"#fn1\">[1]</a>以及行内图注<img class=\"qqreader-footnote\" alt=\"微信读书风格脚注内容\"/>。</p>\n"
        "  <blockquote>\n"
        "    <p>外层一级引用段落：床前明月光，<br/>疑是地上霜。</p>\n"
        "    <blockquote>\n"
        "      <p align=\"center\">内层二级居中引用段落。</p>\n"
        "    </blockquote>\n"
        "  </blockquote>\n"
        "  <hr/>\n"
        "  <h2 id=\"section-anchor\">第二节 锚点与代码</h2>\n"
        "  <h3>1.2.1 纯 C 代码块</h3>\n"
        "  <pre>\nint add(int a, int b) {\n\treturn a + b;\n}\n</pre>\n"
        "  <aside epub:type=\"footnote\" id=\"fn1\">\n"
        "    <p>EPUB3 标准脚注第一行。<br/>标准脚注第二行。<a epub:type=\"backlink\" href=\"#top\">↩</a></p>\n"
        "  </aside>\n"
        "  <hr/>\n"
        "</body>\n"
        "</html>\n";

    const char *ch2_xhtml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:xlink=\"http://www.w3.org/1999/xlink\">\n"
        "<head><title>Ch2</title></head>\n"
        "<body>\n"
        "  <h1>第二章 插图与装饰线</h1>\n"
        "  <p>段前导语，紧接块级插图：</p>\n"
        "  <div><img src=\"../Images/illust.png\" alt=\"棋盘格高清插图\"/></div>\n"
        "  <svg viewBox=\"0 0 1600 900\"><title>SVG 内部噪声文字不应进入正文</title>"
        "<image xlink:href=\"../Images/illust.png\"/></svg>\n"
        "  <p style=\"text-align: right\">右对齐收尾签名段落，重复文字提升压缩率。右对齐收尾签名段落，重复文字提升压缩率。</p>\n"
        "  <hr/>\n"
        "</body>\n"
        "</html>\n";

    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    if (!mz_zip_writer_init_file(&zip, epub_path, 0u)) {
        free(cover_jpg);
        free(illust_png);
        free(icon_png);
        return false;
    }

    bool ok = mz_zip_writer_add_mem(&zip, "mimetype", mimetype, strlen(mimetype), MZ_NO_COMPRESSION)
           && mz_zip_writer_add_mem(&zip, "META-INF/container.xml", container_xml, strlen(container_xml), MZ_DEFAULT_COMPRESSION)
           && mz_zip_writer_add_mem(&zip, "OEBPS/content.opf", content_opf, strlen(content_opf), MZ_DEFAULT_COMPRESSION)
           && mz_zip_writer_add_mem(&zip, "OEBPS/nav.xhtml", nav_xhtml, strlen(nav_xhtml), MZ_DEFAULT_COMPRESSION)
           && mz_zip_writer_add_mem(&zip, "OEBPS/Text/empty.xhtml", empty_xhtml, strlen(empty_xhtml), MZ_DEFAULT_COMPRESSION)
           && mz_zip_writer_add_mem(&zip, "OEBPS/Text/ch1.xhtml", ch1_xhtml, strlen(ch1_xhtml), MZ_DEFAULT_COMPRESSION)
           && mz_zip_writer_add_mem(&zip, "OEBPS/Text/ch2.xhtml", ch2_xhtml, strlen(ch2_xhtml), MZ_DEFAULT_COMPRESSION)
           && mz_zip_writer_add_mem(&zip, "OEBPS/Images/cover.jpg", cover_jpg, cover_len, MZ_NO_COMPRESSION)
           && mz_zip_writer_add_mem(&zip, "OEBPS/Images/illust.png", illust_png, illust_len, MZ_NO_COMPRESSION)
           && mz_zip_writer_add_mem(&zip, "OEBPS/Images/icon alpha.png", icon_png, icon_len, MZ_NO_COMPRESSION)
           && mz_zip_writer_finalize_archive(&zip);

    (void)mz_zip_writer_end(&zip);
    free(cover_jpg);
    free(illust_png);
    free(icon_png);
    return ok;
}

/* -------------------------------------------------------------------------
 * Test 3: epub2ikb Full EPUB 3 Validation, Byte-for-Byte Determinism, Modes
 * ------------------------------------------------------------------------- */
static void test_epub2ikb_full_epub3_and_modes(void) {
    char tmp_dir[256];
    CHECK(make_temp_test_dir("epub3", tmp_dir, sizeof(tmp_dir)));

    char epub_path[512], ikb1_path[512], ikb2_path[512];
    char ikb_bayer[512], ikb_fs[512], ikb_pass[512], ikb_noimg[512];
    (void)snprintf(epub_path, sizeof(epub_path), "%s/book.epub", tmp_dir);
    (void)snprintf(ikb1_path, sizeof(ikb1_path), "%s/book1.ikb", tmp_dir);
    (void)snprintf(ikb2_path, sizeof(ikb2_path), "%s/book2.ikb", tmp_dir);
    (void)snprintf(ikb_bayer, sizeof(ikb_bayer), "%s/book_bayer.ikb", tmp_dir);
    (void)snprintf(ikb_fs, sizeof(ikb_fs), "%s/book_fs.ikb", tmp_dir);
    (void)snprintf(ikb_pass, sizeof(ikb_pass), "%s/book_pass.ikb", tmp_dir);
    (void)snprintf(ikb_noimg, sizeof(ikb_noimg), "%s/book_noimg.ikb", tmp_dir);

    size_t orig_cover_bytes  = 0u;
    size_t orig_illust_bytes = 0u;
    CHECK(build_rich_test_epub3(epub_path, &orig_cover_bytes, &orig_illust_bytes));

    /* 1. Default mode (I4, dither=none, image-width=640) run twice -> byte-for-byte identical! */
    char *const argv1[] = { (char *)IKB_EPUB2IKB_BIN, epub_path, (char *)"-o", ikb1_path, NULL };
    char *const argv2[] = { (char *)IKB_EPUB2IKB_BIN, epub_path, (char *)"-o", ikb2_path, NULL };
    CHECK(run_cmd_argv(argv1, "") == 0);
    CHECK(run_cmd_argv(argv2, "") == 0);

    size_t sz1 = 0u, sz2 = 0u;
    uint8_t *b1 = read_disk_file(ikb1_path, &sz1);
    uint8_t *b2 = read_disk_file(ikb2_path, &sz2);
    CHECK(b1 != NULL && b2 != NULL);
    CHECK(sz1 == sz2 && sz1 > IKB_HEADER_SIZE);
    CHECK(memcmp(b1, b2, sz1) == 0);
    free(b1);
    free(b2);

    CHECK(run_inspect_verify(ikb1_path));

    /* 2. Deep verification of converted EPUB 3 .ikb */
    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_stdio_file_t st;
    ikb_io_t io;
    CHECK(ikb_stdio_open_read(&st, ikb1_path, &io) == IKB_OK);

    ikb_reader_t br;
    CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
    CHECK((br.hdr.flags & IKB_FLAG_HAS_COVER) != 0u);
    CHECK((br.hdr.flags & IKB_FLAG_HAS_TOC) != 0u);
    /* empty.xhtml and linear="no" nav.xhtml skipped -> exactly 2 chapters (ch1, ch2)! */
    CHECK(br.hdr.chapter_count == 2u);
    CHECK(br.hdr.toc_count == 3u);
    CHECK(ikb_verify_index_uids(&br, alloc) == IKB_OK);

    /* Metadata check (including 2 repeated AUTHOR TLVs!) */
    collected_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    CHECK(ikb_read_meta(&br, alloc, collect_meta_cb, &meta) == IKB_OK);
    CHECK(strcmp(meta.title, "墨水屏图文排版全集 & 规范验证") == 0);
    CHECK(meta.author_count == 2u);
    CHECK(strcmp(meta.authors[0], "鲁迅") == 0);
    CHECK(strcmp(meta.authors[1], "苏轼") == 0);
    CHECK(strcmp(meta.lang, "zh-CN") == 0);
    CHECK(strcmp(meta.book_id, "urn:uuid:epub3-test-2026") == 0);
    CHECK(strcmp(meta.publisher, "InkBook Press") == 0);
    CHECK(strcmp(meta.description, "纯 C11 电子书格式转换器集成测试样本。") == 0);
    CHECK(strcmp(meta.generator, "epub2ikb/1.0") == 0);
    CHECK(!meta.has_created_at);

    /* Cover check: 800x1000 downscaled to 640x800 I4, DITHERED == 0 */
    ikb_cover_hdr_t chdr;
    uint8_t *cover_l8 = (uint8_t *)malloc(640u * 800u);
    CHECK(cover_l8 != NULL);
    CHECK(ikb_decode_cover(&br, alloc, IKB_PIX_L8, IKB_DITHER_NONE, &chdr, cover_l8, 640u * 800u) == IKB_OK);
    CHECK(chdr.orig_w == 800u && chdr.orig_h == 1000u);
    CHECK(chdr.enc_w == 640u && chdr.enc_h == 800u);
    CHECK(chdr.pixel_fmt == IKB_PIX_I4);
    CHECK((chdr.flags & IKB_IMG_FLAG_DITHERED) == 0u);
    free(cover_l8);

    /* TOC check: nested nav.xhtml + non-zero #section-anchor text_offset! */
    collected_toc_t toc;
    memset(&toc, 0, sizeof(toc));
    CHECK(ikb_read_toc(&br, alloc, collect_toc_cb, &toc) == IKB_OK);
    CHECK(toc.count == 3u);
    CHECK(toc.entries[0].chapter_index == 0u && toc.entries[0].text_offset == 0u && toc.entries[0].level == 0u);
    CHECK(strcmp(toc.titles[0], "第一章 语义与实体") == 0);
    CHECK(toc.entries[1].chapter_index == 0u && toc.entries[1].text_offset > 0u && toc.entries[1].level == 1u);
    CHECK(strcmp(toc.titles[1], "第二节 锚点与代码") == 0);
    CHECK(toc.entries[2].chapter_index == 1u && toc.entries[2].text_offset == 0u && toc.entries[2].level == 0u);
    CHECK(strcmp(toc.titles[2], "第二章 插图与装饰线") == 0);

    /* Chapter 0 (ch1.xhtml) deep check */
    {
        ikc_reader_t cr;
        CHECK(ikb_open_chapter(&br, 0u, &cr) == IKB_OK);
        void *owner = NULL;
        ikc_chapter_view_t view;
        CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_OK);

        /* Verify TOC #section-anchor points to exact UTF-8 byte of "第二节 锚点与代码"! */
        const char *sec_title = "第二节 锚点与代码";
        CHECK(toc.entries[1].text_offset + strlen(sec_title) <= view.text_size);
        CHECK(memcmp(view.text + toc.entries[1].text_offset, sec_title, strlen(sec_title)) == 0);

        /* Verify <head>/<style>/<script> noise and <aside> footnote body were NOT leaked into Text */
        char *txt_z = (char *)malloc((size_t)view.text_size + 1u);
        CHECK(txt_z != NULL);
        memcpy(txt_z, view.text, view.text_size);
        txt_z[view.text_size] = '\0';
        CHECK(strstr(txt_z, "Hidden Head Title") == NULL);
        CHECK(strstr(txt_z, "hidden css") == NULL);
        CHECK(strstr(txt_z, "hidden js") == NULL);
        CHECK(strstr(txt_z, "EPUB3 标准脚注第一行") == NULL);
        /* Verify entities, soft break U+2028, soft hyphen U+00AD, and '\t' inside <pre> */
        CHECK(strstr(txt_z, "“墨屏”——") != NULL);
        CHECK(strstr(txt_z, "e\xC2\xADink") != NULL);
        CHECK(strstr(txt_z, "床前明月光，\xE2\x80\xA8疑是地上霜。") != NULL);
        CHECK(strstr(txt_z, "\treturn a + b;") != NULL);
        free(txt_z);

        /* Verify all Span kinds present in Chapter 0 (and mid-chapter HR kept, trailing HR dropped!) */
        uint32_t seen_kinds = 0u;
        uint32_t hr_count = 0u;
        bool saw_quote1 = false, saw_quote2 = false, saw_h1 = false, saw_h2 = false, saw_h3 = false;
        for (uint32_t i = 0u; i < view.span_count; i++) {
            ikb_span_t sp;
            CHECK(ikc_view_span(&view, i, &sp) == IKB_OK);
            if (sp.kind < 32u) {
                seen_kinds |= (1u << sp.kind);
            }
            if (sp.kind == IKB_SPAN_HR) hr_count++;
            if (sp.kind == IKB_SPAN_QUOTE && sp.arg == 1u) saw_quote1 = true;
            if (sp.kind == IKB_SPAN_QUOTE && sp.arg == 2u) saw_quote2 = true;
            if (sp.kind == IKB_SPAN_HEADING && sp.arg == 1u) saw_h1 = true;
            if (sp.kind == IKB_SPAN_HEADING && sp.arg == 2u) saw_h2 = true;
            if (sp.kind == IKB_SPAN_HEADING && sp.arg == 3u) saw_h3 = true;
        }
        CHECK(hr_count == 1u); /* mid-chapter <hr/> kept; trailing <hr/> dropped! */
        CHECK(saw_h1 && saw_h2 && saw_h3 && saw_quote1 && saw_quote2);
        CHECK((seen_kinds & (1u << IKB_SPAN_CODE_BLOCK)) != 0u);
        CHECK((seen_kinds & (1u << IKB_SPAN_ALIGN)) != 0u);
        CHECK((seen_kinds & (1u << IKB_SPAN_BOLD)) != 0u);
        CHECK((seen_kinds & (1u << IKB_SPAN_ITALIC)) != 0u);
        CHECK((seen_kinds & (1u << IKB_SPAN_UNDERLINE)) != 0u);
        CHECK((seen_kinds & (1u << IKB_SPAN_STRIKE)) != 0u);
        CHECK((seen_kinds & (1u << IKB_SPAN_INLINE_CODE)) != 0u);
        CHECK((seen_kinds & (1u << IKB_SPAN_SUP)) != 0u);
        CHECK((seen_kinds & (1u << IKB_SPAN_SUB)) != 0u);

        /* Verify both Footnotes (EPUB3 noteref/aside with U+2028 & stripped backlink + qqreader-footnote) */
        CHECK(view.footnote_count == 2u);
        ikb_footnote_t fn0, fn1;
        const char *fn0_txt = NULL, *fn1_txt = NULL;
        CHECK(ikc_view_footnote(&view, 0u, &fn0, &fn0_txt) == IKB_OK);
        CHECK(ikc_view_footnote(&view, 1u, &fn1, &fn1_txt) == IKB_OK);
        const char *exp_fn0 = "EPUB3 标准脚注第一行。\xE2\x80\xA8标准脚注第二行。";
        const char *exp_fn1 = "微信读书风格脚注内容";
        CHECK(fn0.str_len == strlen(exp_fn0) && memcmp(fn0_txt, exp_fn0, fn0.str_len) == 0);
        CHECK(fn1.str_len == strlen(exp_fn1) && memcmp(fn1_txt, exp_fn1, fn1.str_len) == 0);

        /* Verify RGBA inline icon: IS_INLINE | TRANSPARENT_WHITE, transparent border composited to 0xFF white! */
        CHECK(view.image_count == 1u);
        ikb_image_info_t im0;
        const char *alt0 = NULL;
        CHECK(ikc_view_image(&view, 0u, &im0, &alt0) == IKB_OK);
        CHECK(im0.enc_w == 24u && im0.enc_h == 20u);
        CHECK((im0.flags & IKB_IMG_FLAG_IS_INLINE) != 0u);
        CHECK((im0.flags & IKB_IMG_FLAG_TRANSPARENT_WHITE) != 0u);
        CHECK(im0.alt_len == strlen("透明徽标") && memcmp(alt0, "透明徽标", im0.alt_len) == 0);

        uint8_t icon_l8[24 * 20];
        CHECK(ikc_decode_image(&cr, &im0, alloc, IKB_PIX_L8, IKB_DITHER_NONE, icon_l8, sizeof(icon_l8)) == IKB_OK);
        CHECK(icon_l8[0] == 0xFFu);             /* corner was RGBA(0,0,0,0) -> composited onto white! */
        CHECK(icon_l8[10 * 24 + 12] == 0x00u);  /* center was RGBA(0,0,0,255) -> black! */

        alloc->free(alloc->ctx, owner);
    }

    /* Chapter 1 (ch2.xhtml) check: 2 block images (<div><img> + <svg><image>), >2x box downscale 1600x900 -> 640x360 */
    {
        ikc_reader_t cr;
        CHECK(ikb_open_chapter(&br, 1u, &cr) == IKB_OK);
        void *owner = NULL;
        ikc_chapter_view_t view;
        CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_OK);
        CHECK(view.image_count == 2u);

        char *txt_z = (char *)malloc((size_t)view.text_size + 1u);
        CHECK(txt_z != NULL);
        memcpy(txt_z, view.text, view.text_size);
        txt_z[view.text_size] = '\0';
        CHECK(strstr(txt_z, "SVG 内部噪声") == NULL);
        free(txt_z);

        for (uint16_t m = 0u; m < 2u; m++) {
            ikb_image_info_t im;
            const char *alt = NULL;
            CHECK(ikc_view_image(&view, m, &im, &alt) == IKB_OK);
            CHECK(im.orig_w == 1600u && im.orig_h == 900u);
            CHECK(im.enc_w == 640u && im.enc_h == 360u);
            CHECK((im.flags & IKB_IMG_FLAG_IS_INLINE) == 0u);
            /* Standalone block-image paragraph check */
            CHECK(im.text_offset > 0u && view.text[im.text_offset - 1u] == '\n');
            CHECK(im.text_offset + 3u < view.text_size && view.text[im.text_offset + 3u] == '\n');
            /* Checkerboard image compresses strongly via LZ4_RAW or PACKBITS */
            CHECK(im.data_size < im.raw_size);
        }
        alloc->free(alloc->ctx, owner);
    }
    ikb_stdio_close(&st);

    /* 3. Mode: --dither bayer & --dither fs */
    char *const argv_bayer[] = {
        (char *)IKB_EPUB2IKB_BIN, epub_path, (char *)"-o", ikb_bayer,
        (char *)"--dither", (char *)"bayer", NULL
    };
    char *const argv_fs[] = {
        (char *)IKB_EPUB2IKB_BIN, epub_path, (char *)"-o", ikb_fs,
        (char *)"--dither", (char *)"fs", NULL
    };
    CHECK(run_cmd_argv(argv_bayer, "") == 0);
    CHECK(run_cmd_argv(argv_fs, "") == 0);
    CHECK(run_inspect_verify(ikb_bayer));
    CHECK(run_inspect_verify(ikb_fs));

    for (int mode = 0; mode < 2; mode++) {
        const char *mpath = (mode == 0) ? ikb_bayer : ikb_fs;
        CHECK(ikb_stdio_open_read(&st, mpath, &io) == IKB_OK);
        CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
        ikb_cover_hdr_t dchdr;
        uint8_t *tmp_c = (uint8_t *)malloc(br.hdr.cover_size);
        CHECK(tmp_c != NULL);
        CHECK(ikb_read_cover(&br, &dchdr, tmp_c, br.hdr.cover_size) == IKB_OK);
        CHECK((dchdr.flags & IKB_IMG_FLAG_DITHERED) != 0u);
        free(tmp_c);
        ikb_stdio_close(&st);
    }

    /* 4. Mode: --image-fmt passthrough */
    char *const argv_pass[] = {
        (char *)IKB_EPUB2IKB_BIN, epub_path, (char *)"-o", ikb_pass,
        (char *)"--image-fmt", (char *)"passthrough", NULL
    };
    CHECK(run_cmd_argv(argv_pass, "") == 0);
    CHECK(run_inspect_verify(ikb_pass));
    CHECK(ikb_stdio_open_read(&st, ikb_pass, &io) == IKB_OK);
    CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
    {
        ikb_cover_hdr_t pchdr;
        uint8_t *cblob = (uint8_t *)malloc(orig_cover_bytes);
        CHECK(cblob != NULL);
        CHECK(ikb_read_cover(&br, &pchdr, cblob, orig_cover_bytes) == IKB_OK);
        CHECK(pchdr.pixel_fmt == IKB_PIX_JPEG && pchdr.codec == IKB_CODEC_RAW);
        CHECK(pchdr.enc_w == 800u && pchdr.enc_h == 1000u && pchdr.stride == 0u);
        CHECK(pchdr.data_size == (uint32_t)orig_cover_bytes);
        free(cblob);

        ikc_reader_t cr;
        CHECK(ikb_open_chapter(&br, 1u, &cr) == IKB_OK);
        void *owner = NULL;
        ikc_chapter_view_t view;
        CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_OK);
        ikb_image_info_t im;
        const char *alt = NULL;
        CHECK(ikc_view_image(&view, 0u, &im, &alt) == IKB_OK);
        CHECK(im.pixel_fmt == IKB_PIX_PNG && im.codec == IKB_CODEC_RAW);
        CHECK(im.enc_w == 1600u && im.enc_h == 900u && im.stride == 0u);
        CHECK(im.data_size == (uint32_t)orig_illust_bytes && im.raw_size == (uint32_t)orig_illust_bytes);
        alloc->free(alloc->ctx, owner);
    }
    ikb_stdio_close(&st);

    /* 5. Mode: --no-images (IKB_PIX_NONE without SOURCE_MISSING, preserving orig_w/orig_h and alt) */
    char *const argv_noimg[] = {
        (char *)IKB_EPUB2IKB_BIN, epub_path, (char *)"-o", ikb_noimg,
        (char *)"--no-images", NULL
    };
    CHECK(run_cmd_argv(argv_noimg, "") == 0);
    CHECK(run_inspect_verify(ikb_noimg));
    CHECK(ikb_stdio_open_read(&st, ikb_noimg, &io) == IKB_OK);
    CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
    CHECK((br.hdr.flags & IKB_FLAG_HAS_COVER) == 0u);
    {
        ikc_reader_t cr;
        CHECK(ikb_open_chapter(&br, 1u, &cr) == IKB_OK);
        CHECK((cr.hdr.flags & IKC_FLAG_HAS_MISSING_IMAGES) == 0u);
        void *owner = NULL;
        ikc_chapter_view_t view;
        CHECK(ikc_load_meta_and_text(&cr, alloc, alloc, &owner, &view) == IKB_OK);
        ikb_image_info_t im;
        const char *alt = NULL;
        CHECK(ikc_view_image(&view, 0u, &im, &alt) == IKB_OK);
        CHECK(im.pixel_fmt == IKB_PIX_NONE);
        CHECK((im.flags & IKB_IMG_FLAG_SOURCE_MISSING) == 0u);
        CHECK(im.orig_w == 1600u && im.orig_h == 900u);
        CHECK(im.enc_w == 0u && im.enc_h == 0u && im.data_size == 0u);
        CHECK(im.alt_len == strlen("棋盘格高清插图") && memcmp(alt, "棋盘格高清插图", im.alt_len) == 0);
        alloc->free(alloc->ctx, owner);
    }
    ikb_stdio_close(&st);

    /* 6. Modes: --image-fmt i1, i2, and l8 (with --dither bayer -> DITHERED must NOT be set on 8-bpp L8!) */
    char ikb_i1[512], ikb_i2[512], ikb_l8[512];
    (void)snprintf(ikb_i1, sizeof(ikb_i1), "%s/book_i1.ikb", tmp_dir);
    (void)snprintf(ikb_i2, sizeof(ikb_i2), "%s/book_i2.ikb", tmp_dir);
    (void)snprintf(ikb_l8, sizeof(ikb_l8), "%s/book_l8.ikb", tmp_dir);

    char *const argv_i1[] = {
        (char *)IKB_EPUB2IKB_BIN, epub_path, (char *)"-o", ikb_i1,
        (char *)"--image-fmt", (char *)"i1", (char *)"--dither", (char *)"fs", NULL
    };
    char *const argv_i2[] = {
        (char *)IKB_EPUB2IKB_BIN, epub_path, (char *)"-o", ikb_i2,
        (char *)"--image-fmt", (char *)"i2", (char *)"--dither", (char *)"bayer", NULL
    };
    char *const argv_l8[] = {
        (char *)IKB_EPUB2IKB_BIN, epub_path, (char *)"-o", ikb_l8,
        (char *)"--image-fmt", (char *)"l8", (char *)"--dither", (char *)"bayer",
        (char *)"--raw-text", (char *)"--timestamp", (char *)"1760000000", NULL
    };
    CHECK(run_cmd_argv(argv_i1, "") == 0 && run_inspect_verify(ikb_i1));
    CHECK(run_cmd_argv(argv_i2, "") == 0 && run_inspect_verify(ikb_i2));
    CHECK(run_cmd_argv(argv_l8, "") == 0 && run_inspect_verify(ikb_l8));

    CHECK(ikb_stdio_open_read(&st, ikb_l8, &io) == IKB_OK);
    CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
    {
        ikb_cover_hdr_t l8chdr;
        uint8_t *tmp_c = (uint8_t *)malloc(br.hdr.cover_size);
        CHECK(tmp_c != NULL);
        CHECK(ikb_read_cover(&br, &l8chdr, tmp_c, br.hdr.cover_size) == IKB_OK);
        CHECK(l8chdr.pixel_fmt == IKB_PIX_L8);
        CHECK((l8chdr.flags & IKB_IMG_FLAG_DITHERED) == 0u); /* bpp == 8 -> DITHERED must be 0! */
        free(tmp_c);
    }
    ikb_stdio_close(&st);

    remove(ikb_i1);
    remove(ikb_i2);
    remove(ikb_l8);
    remove(epub_path);
    remove(ikb1_path);
    remove(ikb2_path);
    remove(ikb_bayer);
    remove(ikb_fs);
    remove(ikb_pass);
    remove(ikb_noimg);
    rmdir(tmp_dir);
}

/* -------------------------------------------------------------------------
 * Test 4: epub2ikb EPUB 2 (NCX + meta cover), Missing Image & Malformed HTML
 * ------------------------------------------------------------------------- */
static void test_epub2ikb_epub2_ncx_missing_img_and_split(void) {
    char tmp_dir[256];
    CHECK(make_temp_test_dir("epub2", tmp_dir, sizeof(tmp_dir)));

    char epub_path[512], ikb_path[512];
    (void)snprintf(epub_path, sizeof(epub_path), "%s/legacy.epub", tmp_dir);
    (void)snprintf(ikb_path, sizeof(ikb_path), "%s/legacy.ikb", tmp_dir);

    size_t icon_len = 0u;
    uint8_t *icon_png = make_test_inline_rgba_png(&icon_len);
    CHECK(icon_png != NULL);

    const char *container_xml =
        "<?xml version=\"1.0\"?>\n"
        "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
        "  <rootfiles><rootfile full-path=\"OPS/package.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles>\n"
        "</container>";

    const char *package_opf =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\" unique-identifier=\"uid\">\n"
        "  <metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
        "    <dc:title>EPUB2 容错与拆章测试</dc:title>\n"
        "    <dc:creator>测试员</dc:creator>\n"
        "    <dc:identifier id=\"uid\">epub2-001</dc:identifier>\n"
        "    <meta name=\"cover\" content=\"cover-img\"/>\n"
        "  </metadata>\n"
        "  <manifest>\n"
        "    <item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>\n"
        "    <item id=\"cover-img\" href=\"cover.png\" media-type=\"image/png\"/>\n"
        "    <item id=\"c1\" href=\"ch1.html\" media-type=\"application/xhtml+xml\"/>\n"
        "    <item id=\"notes\" href=\"notes.html\" media-type=\"application/xhtml+xml\"/>\n"
        "  </manifest>\n"
        "  <spine toc=\"ncx\">\n"
        "    <itemref idref=\"c1\"/>\n"
        "    <itemref idref=\"notes\"/>\n"
        "  </spine>\n"
        "</package>";

    const char *toc_ncx =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">\n"
        "  <navMap>\n"
        "    <navPoint id=\"np1\" playOrder=\"1\">\n"
        "      <navLabel><text>第一部分 开头</text></navLabel>\n"
        "      <content src=\"ch1.html\"/>\n"
        "      <navPoint id=\"np2\" playOrder=\"2\">\n"
        "        <navLabel><text>第二部分 拆分后锚点</text></navLabel>\n"
        "        <content src=\"ch1.html#part2\"/>\n"
        "      </navPoint>\n"
        "    </navPoint>\n"
        "  </navMap>\n"
        "</ncx>";

    /* Includes misnested <b><i></b></i>, bad numeric entities &#0; &#xD800;, unclosed comment/tag tolerance,
     * missing image nonexistent.png, and enough paragraphs to split into 2 chapters under --max-chapter-bytes 180! */
    const char *ch1_html =
        "<html><body>"
        "<h1><b>第</b><b>一</b><b>部</b><b>分</b> 开头</h1>"
        "<p>容错标签：<b>粗体 <i>粗斜体</b> 纯斜体</i> 与异常实体 &#0; &#xD800; AT&T 原样保留"
        "<a role=\"doc-noteref\" href=\"notes.html#fn_ext\">*</a>。生僻字"
        "<img width=\"15\" src=\"glyph.svg\" alt=\"\"/>Inline测试。</p>"
        "<p><img src=\"nonexistent.png\" alt=\"缺失插图占位\"></p>"
        "<h2 id=\"part2\">第二部分 拆分后锚点</h2>"
        "<p>拆分到第二物理章节后的正文段落，验证跨拆章 TOC 锚点重映射准确性。</p>"
        "</body></html>";

    const char *glyph_svg =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"60pt\" height=\"61pt\" viewBox=\"0 0 60 61\"/>";

    const char *notes_html =
        "<html><body>"
        "<div role=\"doc-endnotes\"><div role=\"doc-footnote\" id=\"fn_ext\">跨文件尾注解析内容。</div></div>"
        "</body></html>";

    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    CHECK(mz_zip_writer_init_file(&zip, epub_path, 0u));
    CHECK(mz_zip_writer_add_mem(&zip, "META-INF/container.xml", container_xml, strlen(container_xml), MZ_DEFAULT_COMPRESSION));
    CHECK(mz_zip_writer_add_mem(&zip, "OPS/package.opf", package_opf, strlen(package_opf), MZ_DEFAULT_COMPRESSION));
    CHECK(mz_zip_writer_add_mem(&zip, "OPS/toc.ncx", toc_ncx, strlen(toc_ncx), MZ_DEFAULT_COMPRESSION));
    CHECK(mz_zip_writer_add_mem(&zip, "OPS/cover.png", icon_png, icon_len, MZ_NO_COMPRESSION));
    CHECK(mz_zip_writer_add_mem(&zip, "OPS/ch1.html", ch1_html, strlen(ch1_html), MZ_DEFAULT_COMPRESSION));
    CHECK(mz_zip_writer_add_mem(&zip, "OPS/glyph.svg", glyph_svg, strlen(glyph_svg), MZ_DEFAULT_COMPRESSION));
    CHECK(mz_zip_writer_add_mem(&zip, "OPS/notes.html", notes_html, strlen(notes_html), MZ_DEFAULT_COMPRESSION));
    CHECK(mz_zip_writer_finalize_archive(&zip));
    (void)mz_zip_writer_end(&zip);
    free(icon_png);

    char *const argv[] = {
        (char *)IKB_EPUB2IKB_BIN, epub_path, (char *)"-o", ikb_path,
        (char *)"--max-chapter-bytes", (char *)"160",
        NULL
    };
    CHECK(run_cmd_argv(argv, "") == 0);
    CHECK(run_inspect_verify(ikb_path));

    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    ikb_stdio_file_t st;
    ikb_io_t io;
    CHECK(ikb_stdio_open_read(&st, ikb_path, &io) == IKB_OK);

    ikb_reader_t br;
    CHECK(ikb_open(&br, &io, NULL) == IKB_OK);
    CHECK((br.hdr.flags & IKB_FLAG_HAS_COVER) != 0u);
    CHECK(br.hdr.chapter_count >= 2u);
    CHECK(br.hdr.toc_count == 2u);

    collected_toc_t toc;
    memset(&toc, 0, sizeof(toc));
    CHECK(ikb_read_toc(&br, alloc, collect_toc_cb, &toc) == IKB_OK);
    CHECK(toc.entries[0].chapter_index == 0u && toc.entries[0].level == 0u);
    /* Verify #part2 anchor was remapped cleanly into the split second physical chapter! */
    CHECK(toc.entries[1].chapter_index >= 1u && toc.entries[1].level == 1u);

    /* Verify inline SVG glyph & missing block image both set SOURCE_MISSING + HAS_MISSING_IMAGES */
    ikc_reader_t cr0;
    CHECK(ikb_open_chapter(&br, 0u, &cr0) == IKB_OK);
    CHECK((cr0.hdr.flags & IKC_FLAG_HAS_MISSING_IMAGES) != 0u);
    void *owner0 = NULL;
    ikc_chapter_view_t view0;
    CHECK(ikc_load_meta_and_text(&cr0, alloc, alloc, &owner0, &view0) == IKB_OK);
    CHECK(view0.image_count == 2u);
    CHECK(view0.footnote_count == 1u);
    ikb_footnote_t efn;
    const char *efn_txt = NULL;
    CHECK(ikc_view_footnote(&view0, 0u, &efn, &efn_txt) == IKB_OK);
    CHECK(efn.str_len == strlen("跨文件尾注解析内容。")
          && memcmp(efn_txt, "跨文件尾注解析内容。", efn.str_len) == 0);
    ikb_image_info_t sim, mim;
    const char *malt = NULL;
    CHECK(ikc_view_image(&view0, 0u, &sim, &malt) == IKB_OK);
    CHECK(sim.pixel_fmt == IKB_PIX_NONE);
    CHECK((sim.flags & (IKB_IMG_FLAG_IS_INLINE | IKB_IMG_FLAG_SOURCE_MISSING))
          == (IKB_IMG_FLAG_IS_INLINE | IKB_IMG_FLAG_SOURCE_MISSING));
    CHECK(sim.orig_w == 60u && sim.orig_h == 61u);
    CHECK(ikc_view_image(&view0, 1u, &mim, &malt) == IKB_OK);
    CHECK(mim.pixel_fmt == IKB_PIX_NONE);
    CHECK((mim.flags & IKB_IMG_FLAG_IS_INLINE) == 0u);
    CHECK((mim.flags & IKB_IMG_FLAG_SOURCE_MISSING) != 0u);
    alloc->free(alloc->ctx, owner0);

    /* Verify TOC[1] points to "第二部分 拆分后锚点" in its split target chapter */
    ikc_reader_t cr1;
    CHECK(ikb_open_chapter(&br, toc.entries[1].chapter_index, &cr1) == IKB_OK);
    void *owner1 = NULL;
    ikc_chapter_view_t view1;
    CHECK(ikc_load_meta_and_text(&cr1, alloc, alloc, &owner1, &view1) == IKB_OK);
    const char *p2_title = "第二部分 拆分后锚点";
    CHECK(toc.entries[1].text_offset + strlen(p2_title) <= view1.text_size);
    CHECK(memcmp(view1.text + toc.entries[1].text_offset, p2_title, strlen(p2_title)) == 0);
    alloc->free(alloc->ctx, owner1);

    ikb_stdio_close(&st);
    remove(epub_path);
    remove(ikb_path);
    rmdir(tmp_dir);
}

int main(void) {
    printf("Running InkBook Phase 3 pure-C converter tests...\n");
    RUN_TEST(test_txt2ikb_multivol_and_determinism);
    RUN_TEST(test_txt2ikb_plain_notoc_and_splitting);
    RUN_TEST(test_txt2ikb_single_long_paragraph);
    RUN_TEST(test_epub2ikb_full_epub3_and_modes);
    RUN_TEST(test_epub2ikb_epub2_ncx_missing_img_and_split);

    printf("Converter tests complete: %d/%d passed.\n",
           g_tests_run - g_tests_failed, g_tests_run);
    return (g_tests_failed == 0) ? 0 : 1;
}
