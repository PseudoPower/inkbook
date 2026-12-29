#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "font_builtin.h"
#include "font_ttf.h"
#include "ikb/ikb_book.h"
#include "ikb/ikb_chapter.h"
#include "ikb/ikb_codec.h"
#include "ikb_stdio.h"
#include "image_stb.h"
#include "reader/rd_session.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
    bool     oom;
} png_sink_buf_t;

static void png_write_cb(void *context, void *data, int size) {
    png_sink_buf_t *b = (png_sink_buf_t *)context;
    if (b->oom || size <= 0) {
        return;
    }
    size_t add = (size_t)size;
    if (b->len + add > b->cap) {
        size_t ncap = (b->cap == 0u) ? 32768u : b->cap * 2u;
        while (ncap < b->len + add) {
            ncap *= 2u;
        }
        uint8_t *nbuf = (uint8_t *)realloc(b->data, ncap);
        if (nbuf == NULL) {
            b->oom = true;
            return;
        }
        b->data = nbuf;
        b->cap  = ncap;
    }
    memcpy(b->data + b->len, data, add);
    b->len += add;
}

static uint64_t monotonic_clock_us(void *ctx) {
    (void)ctx;
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ull;
    }
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void print_usage(FILE *out) {
    fprintf(out,
        "Usage: ikb-render <input.ikb|.ikc> [options] --out <out.png|out.pgm>\n"
        "\n"
        "Options:\n"
        "  --chapter <IDX>     0-based chapter index (default: 0)\n"
        "  --uid <UID>         Select chapter by stable chapter_uid\n"
        "  --page <P>          0-based page index within chapter (default: 0)\n"
        "  --font <path.ttf>   TTF/OTF font path (default: built-in fallback font)\n"
        "  --size <PX>         Base font size in px (default: 28)\n"
        "  --width <W>         Viewport width in px (default: 684)\n"
        "  --height <H>        Viewport height in px (default: 1216)\n"
        "  --fmt <l8|i4|i1>    Framebuffer pixel format (default: l8)\n"
        "  --image-mode <0..3> 0=all, 1=inline-only, 2=alt-box, 3=hidden (default: 0)\n"
        "  --no-justify        Disable body paragraph full justification\n"
        "  --out <path>        Output .png or .pgm file path\n");
}

static bool parse_u32_arg(const char *s, uint32_t *out) {
    if (s == NULL || *s == '\0') {
        return false;
    }
    char *endp = NULL;
    unsigned long v = strtoul(s, &endp, 0);
    if (endp == s || *endp != '\0' || v > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool ends_with_icase(const char *str, const char *suffix) {
    size_t sl = strlen(str);
    size_t fl = strlen(suffix);
    if (sl < fl) {
        return false;
    }
    const char *p = str + (sl - fl);
    for (size_t i = 0u; i < fl; i++) {
        char a = p[i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

static ikb_err_t write_pgm_atomic(const char *path, const uint8_t *l8, uint16_t w, uint16_t h) {
    char hdr[64];
    int hlen = snprintf(hdr, sizeof(hdr), "P5\n%u %u\n255\n", (unsigned)w, (unsigned)h);
    if (hlen <= 0 || (size_t)hlen >= sizeof(hdr)) {
        return IKB_ERR_FORMAT;
    }
    size_t pix_bytes = (size_t)w * (size_t)h;
    size_t tot = (size_t)hlen + pix_bytes;
    uint8_t *buf = (uint8_t *)malloc(tot);
    if (buf == NULL) {
        return IKB_ERR_NOMEM;
    }
    memcpy(buf, hdr, (size_t)hlen);
    memcpy(buf + (size_t)hlen, l8, pix_bytes);
    ikb_err_t err = ikb_atomic_write_buf(path, buf, tot);
    free(buf);
    return err;
}

static ikb_err_t write_png_atomic(const char *path, const uint8_t *l8, uint16_t w, uint16_t h) {
    png_sink_buf_t sink;
    memset(&sink, 0, sizeof(sink));
    int ok = stbi_write_png_to_func(png_write_cb, &sink, (int)w, (int)h, 1, l8, (ptrdiff_t)w);
    if (!ok || sink.oom || sink.data == NULL || sink.len == 0u) {
        free(sink.data);
        return IKB_ERR_IO;
    }
    ikb_err_t err = ikb_atomic_write_buf(path, sink.data, sink.len);
    free(sink.data);
    return err;
}

int main(int argc, char **argv) {
    const char *input_path = NULL;
    const char *out_path   = NULL;
    const char *font_path  = NULL;
    uint32_t chapter_idx   = 0u;
    uint32_t chapter_uid   = 0u;
    bool use_uid           = false;
    uint32_t page_idx      = 0u;
    uint32_t size_px       = 28u;
    uint32_t width         = 684u;
    uint32_t height        = 1216u;
    uint32_t image_mode    = 0u;
    bool justify           = true;
    ikb_pixel_fmt_t fmt    = IKB_PIX_L8;
    const char *fmt_name   = "l8";

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(stdout);
            return 0;
        } else if (strcmp(arg, "--chapter") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &chapter_idx)) {
                fprintf(stderr, "error: invalid --chapter value\n");
                return 1;
            }
        } else if (strcmp(arg, "--uid") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &chapter_uid)) {
                fprintf(stderr, "error: invalid --uid value\n");
                return 1;
            }
            use_uid = true;
        } else if (strcmp(arg, "--page") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &page_idx)) {
                fprintf(stderr, "error: invalid --page value\n");
                return 1;
            }
        } else if (strcmp(arg, "--font") == 0 && i + 1 < argc) {
            font_path = argv[++i];
        } else if (strcmp(arg, "--size") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &size_px) || size_px < 8u || size_px > 256u) {
                fprintf(stderr, "error: invalid --size value (expected 8..256)\n");
                return 1;
            }
        } else if (strcmp(arg, "--width") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &width) || width < 64u || width > 8192u) {
                fprintf(stderr, "error: invalid --width value\n");
                return 1;
            }
        } else if (strcmp(arg, "--height") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &height) || height < 64u || height > 8192u) {
                fprintf(stderr, "error: invalid --height value\n");
                return 1;
            }
        } else if (strcmp(arg, "--fmt") == 0 && i + 1 < argc) {
            const char *f = argv[++i];
            if (strcmp(f, "l8") == 0 || strcmp(f, "L8") == 0) {
                fmt = IKB_PIX_L8;
                fmt_name = "l8";
            } else if (strcmp(f, "i4") == 0 || strcmp(f, "I4") == 0) {
                fmt = IKB_PIX_I4;
                fmt_name = "i4";
            } else if (strcmp(f, "i1") == 0 || strcmp(f, "I1") == 0) {
                fmt = IKB_PIX_I1;
                fmt_name = "i1";
            } else {
                fprintf(stderr, "error: invalid --fmt '%s' (expected l8|i4|i1)\n", f);
                return 1;
            }
        } else if (strcmp(arg, "--image-mode") == 0 && i + 1 < argc) {
            if (!parse_u32_arg(argv[++i], &image_mode) || image_mode > 3u) {
                fprintf(stderr, "error: invalid --image-mode (expected 0..3)\n");
                return 1;
            }
        } else if (strcmp(arg, "--no-justify") == 0) {
            justify = false;
        } else if (strcmp(arg, "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (arg[0] != '-' && input_path == NULL) {
            input_path = arg;
        } else {
            fprintf(stderr, "error: unknown or incomplete argument '%s'\n", arg);
            print_usage(stderr);
            return 1;
        }
    }

    if (input_path == NULL || out_path == NULL) {
        print_usage(stderr);
        return 1;
    }

    bool write_png = ends_with_icase(out_path, ".png");
    bool write_pgm = ends_with_icase(out_path, ".pgm");
    if (!write_png && !write_pgm) {
        fprintf(stderr, "error: --out path must end with .png or .pgm\n");
        return 1;
    }

    int exit_code = 1;
    ikb_stdio_file_t st_file;
    memset(&st_file, 0, sizeof(st_file));
    ikb_io_t io;
    ikb_err_t err = ikb_stdio_open_read(&st_file, input_path, &io);
    if (err != IKB_OK) {
        fprintf(stderr, "error: failed to open '%s': %s\n", input_path, ikb_err_str(err));
        return 1;
    }

    uint8_t magic[4] = { 0 };
    err = io.read_at(io.ctx, 0ull, magic, 4u);
    if (err != IKB_OK) {
        fprintf(stderr, "error: failed to read header magic: %s\n", ikb_err_str(err));
        ikb_stdio_close(&st_file);
        return 1;
    }

    bool is_ikb = (memcmp(magic, "IKB1", 4u) == 0);
    bool is_ikc = (memcmp(magic, "IKC1", 4u) == 0);
    if (!is_ikb && !is_ikc) {
        fprintf(stderr, "error: '%s' is neither an IKB1 book nor an IKC1 chapter\n", input_path);
        ikb_stdio_close(&st_file);
        return 1;
    }

    ikb_reader_t book_reader;
    ikc_reader_t ch_reader;
    rd_ikb_source_t ikb_src;
    rd_ikc_source_t ikc_src;
    rd_source_t source;
    memset(&ikb_src, 0, sizeof(ikb_src));
    memset(&ikc_src, 0, sizeof(ikc_src));

    const ikb_alloc_t *alloc = ikb_stdio_alloc_ptr();
    uint64_t t_open0 = monotonic_clock_us(NULL);

    if (is_ikb) {
        err = ikb_open(&book_reader, &io, NULL);
        if (err == IKB_OK) {
            err = rd_source_from_ikb(&ikb_src, &book_reader, alloc, &source);
        }
    } else {
        err = ikc_open(&ch_reader, &io, NULL);
        if (err == IKB_OK) {
            err = rd_source_from_ikc(&ikc_src, &ch_reader, &source);
        }
    }
    uint64_t t_open1 = monotonic_clock_us(NULL);
    uint32_t container_open_us = (t_open1 >= t_open0) ? (uint32_t)(t_open1 - t_open0) : 0u;

    if (err != IKB_OK) {
        fprintf(stderr, "error: failed to open InkBook source: %s\n", ikb_err_str(err));
        ikb_stdio_close(&st_file);
        return 1;
    }

    rd_builtin_font_t builtin_font;
    rd_ttf_font_t ttf_font;
    memset(&ttf_font, 0, sizeof(ttf_font));
    bool using_ttf = false;
    rd_font_t font;

    if (font_path != NULL) {
        err = rd_ttf_font_open_file(&ttf_font, font_path, &font);
        if (err != IKB_OK) {
            fprintf(stderr, "error: failed to open TTF font '%s': %s\n", font_path, ikb_err_str(err));
            goto cleanup_source;
        }
        using_ttf = true;
    } else {
        rd_builtin_font_init(&builtin_font, &font);
    }

    rd_image_decoder_t img_dec;
    rd_stb_image_decoder_init(&img_dec);

    rd_session_cfg_t scfg;
    rd_session_cfg_default(&scfg);
    scfg.source                   = &source;
    scfg.font                     = &font;
    scfg.image_decoder            = &img_dec;
    scfg.alloc                    = alloc;
    scfg.scratch_alloc            = alloc;
    scfg.clock_fn                 = monotonic_clock_us;
    scfg.layout_cfg.viewport_w    = (uint16_t)width;
    scfg.layout_cfg.viewport_h    = (uint16_t)height;
    scfg.layout_cfg.base_size_px  = (uint16_t)size_px;
    scfg.layout_cfg.image_mode    = (uint8_t)image_mode;
    scfg.layout_cfg.justify       = justify;
    if (width < 120u) {
        scfg.layout_cfg.margin_left  = 8u;
        scfg.layout_cfg.margin_right = 8u;
    }
    if (height < 120u) {
        scfg.layout_cfg.margin_top    = 8u;
        scfg.layout_cfg.margin_bottom = 8u;
    }

    rd_session_t session;
    memset(&session, 0, sizeof(session));

    rd_position_t init_pos = { 0u, 0u };
    const rd_position_t *init_pos_ptr = NULL;
    if (use_uid) {
        init_pos.chapter_uid = chapter_uid;
        init_pos.text_offset = 0u;
        init_pos_ptr = &init_pos;
    }

    err = rd_session_open(&session, &scfg, init_pos_ptr);
    if (err != IKB_OK) {
        fprintf(stderr, "error: rd_session_open failed: %s\n", ikb_err_str(err));
        goto cleanup_font;
    }

    if (use_uid) {
        rd_position_t cur_pos;
        (void)rd_session_get_position(&session, &cur_pos);
        if (cur_pos.chapter_uid != chapter_uid) {
            fprintf(stderr, "error: chapter_uid %" PRIu32 " not found\n", chapter_uid);
            goto cleanup_session;
        }
    } else if (chapter_idx != 0u) {
        err = rd_session_goto_chapter(&session, chapter_idx, 0u);
        if (err != IKB_OK) {
            fprintf(stderr, "error: failed to open chapter %" PRIu32 ": %s\n",
                    chapter_idx, ikb_err_str(err));
            goto cleanup_session;
        }
    }

    uint32_t saved_open_us   = session.last_timings.open_us + container_open_us;
    uint32_t saved_read_us   = session.last_timings.read_us;
    uint32_t saved_layout_us = session.last_timings.layout_us;

    if (page_idx != 0u) {
        err = rd_session_goto_page(&session, page_idx);
        if (err != IKB_OK) {
            rd_page_info_t tmp_info;
            (void)rd_session_get_page_info(&session, &tmp_info);
            fprintf(stderr, "error: page %" PRIu32 " out of range (page_count=%" PRIu32 ")\n",
                    page_idx, tmp_info.page_count);
            goto cleanup_session;
        }
    }

    uint16_t fb_stride = 0u;
    (void)ikb_pixel_calc_stride(fmt, (uint16_t)width, &fb_stride);
    size_t fb_bytes = (size_t)fb_stride * (size_t)height;
    uint8_t *fb_buf = (uint8_t *)malloc(fb_bytes);
    uint8_t *l8_buf = (uint8_t *)malloc((size_t)width * (size_t)height);
    if (fb_buf == NULL || l8_buf == NULL) {
        free(fb_buf);
        free(l8_buf);
        fprintf(stderr, "error: out of memory allocating framebuffer\n");
        goto cleanup_session;
    }

    rd_fb_t fb;
    fb.pixels = fb_buf;
    fb.width  = (uint16_t)width;
    fb.height = (uint16_t)height;
    fb.stride = fb_stride;
    fb.fmt    = fmt;

    err = rd_session_raster_page(&session, &fb);
    if (err != IKB_OK) {
        fprintf(stderr, "error: rd_session_raster_page failed: %s\n", ikb_err_str(err));
        free(fb_buf);
        free(l8_buf);
        goto cleanup_session;
    }

    err = ikb_pixel_convert(fb.pixels, fb.stride, fb.fmt,
                            l8_buf, (uint16_t)width, IKB_PIX_L8,
                            (uint16_t)width, (uint16_t)height,
                            IKB_DITHER_NONE, NULL);
    if (err == IKB_OK) {
        err = write_png
            ? write_png_atomic(out_path, l8_buf, (uint16_t)width, (uint16_t)height)
            : write_pgm_atomic(out_path, l8_buf, (uint16_t)width, (uint16_t)height);
    }

    free(fb_buf);
    free(l8_buf);

    if (err != IKB_OK) {
        fprintf(stderr, "error: failed to write output '%s': %s\n", out_path, ikb_err_str(err));
        goto cleanup_session;
    }

    rd_page_info_t info;
    (void)rd_session_get_page_info(&session, &info);

    printf("ikb-render summary:\n");
    printf("  input:    %s (%s)\n", input_path, is_ikb ? "IKB1" : "IKC1");
    printf("  chapter:  idx=%" PRIu32 " uid=%" PRIu32 "%s\n",
           info.chapter_index, info.chapter_uid, info.missing_chapter ? " [MISSING]" : "");
    printf("  page:     %" PRIu32 " / %" PRIu32 " (0-based %" PRIu32 ")\n",
           info.page_index + 1u, info.page_count, info.page_index);
    printf("  offsets:  [%" PRIu32 " .. %" PRIu32 ") UTF-8 bytes\n",
           info.text_offset, info.text_end_offset);
    printf("  progress: %" PRIu32 ".%" PRIu32 "%% (%" PRIu64 " / %" PRIu64 " bytes)\n",
           info.progress_permille / 10u, info.progress_permille % 10u,
           info.book_done_bytes, info.book_total_bytes);
    printf("  render:   %" PRIu32 "x%" PRIu32 " fmt=%s size=%" PRIu32 "px font=%s\n",
           width, height, fmt_name, size_px, font_path != NULL ? font_path : "builtin");
    printf("  hints:    has_images=%s refresh=%s\n",
           info.has_images ? "yes" : "no",
           info.refresh_hint == RD_REFRESH_GC16 ? "GC16" : "FAST");
    printf("  timings:  open=%" PRIu32 " us, read=%" PRIu32 " us, layout=%" PRIu32 " us, "
           "img=%" PRIu32 " us, raster=%" PRIu32 " us\n",
           saved_open_us, saved_read_us, saved_layout_us,
           info.timings.image_us, info.timings.raster_us);

    rd_page_footnote_t notes[32];
    uint16_t fn_total = rd_session_get_page_footnotes(&session, notes, 32u);
    printf("  footnotes: %" PRIu16 "\n", fn_total);
    uint16_t fn_show = (fn_total < 32u) ? fn_total : 32u;
    for (uint16_t i = 0u; i < fn_show; i++) {
        printf("    [#%" PRIu16 " @%" PRIu32 "] %.*s\n",
               (uint16_t)(notes[i].footnote_index + 1u),
               notes[i].text_offset,
               (int)notes[i].text_len,
               notes[i].text);
    }
    printf("  output:   %s\n", out_path);
    exit_code = 0;

cleanup_session:
    rd_session_close(&session);
cleanup_font:
    if (using_ttf) {
        rd_ttf_font_close(&ttf_font);
    }
cleanup_source:
    if (is_ikb) {
        rd_source_ikb_free(&ikb_src);
    }
    ikb_stdio_close(&st_file);
    return exit_code;
}
