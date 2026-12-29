#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "SDL.h"

#ifndef IKB_TESTDATA_DIR
#define IKB_TESTDATA_DIR "tests/testdata"
#endif

/* Entry point compiled from apps/reader/main_sdl.c with -DIKB_SDL_TEST_ENTRY=1 */
int ikb_sdl_reader_main(int argc, char **argv);

/* -------------------------------------------------------------------------
 * Minimal test harness
 * ------------------------------------------------------------------------- */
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
 * Pure-C11 Headless SDL2 Stub Implementation & Pixel Inspector
 * ------------------------------------------------------------------------- */
struct SDL_Window {
    char   title[512];
    int    w;
    int    h;
    Uint32 flags;
};

struct SDL_Renderer {
    SDL_Window *window;
    Uint32      flags;
};

struct SDL_Texture {
    Uint32    format;
    int       access;
    int       w;
    int       h;
    uint32_t *pixels;
};

typedef void (*stub_wait_hook_fn)(uint32_t wait_step, void *ctx);

typedef struct {
    int               init_calls;
    int               quit_calls;
    int               live_windows;
    int               live_renderers;
    int               live_textures;
    int               update_calls;
    int               present_calls;
    SDL_Window       *last_window;
    SDL_Texture      *last_texture;
    SDL_Event         queue[128];
    uint32_t          queue_len;
    uint32_t          queue_pos;
    uint32_t          wait_step;
    stub_wait_hook_fn on_wait;
    void             *hook_ctx;
} sdl_stub_state_t;

static sdl_stub_state_t g_stub;

static void stub_reset(stub_wait_hook_fn hook, void *ctx) {
    memset(&g_stub, 0, sizeof(g_stub));
    g_stub.on_wait  = hook;
    g_stub.hook_ctx = ctx;
}

static void stub_push_key(SDL_Keycode sym) {
    if (g_stub.queue_len >= 128u) {
        return;
    }
    SDL_Event *ev = &g_stub.queue[g_stub.queue_len++];
    memset(ev, 0, sizeof(*ev));
    ev->type           = SDL_KEYDOWN;
    ev->key.keysym.sym = sym;
}

static void stub_push_click(int x, int y, Uint8 button) {
    if (g_stub.queue_len >= 128u) {
        return;
    }
    SDL_Event *ev = &g_stub.queue[g_stub.queue_len++];
    memset(ev, 0, sizeof(*ev));
    ev->type          = SDL_MOUSEBUTTONDOWN;
    ev->button.button = button;
    ev->button.clicks = 1u;
    ev->button.x      = x;
    ev->button.y      = y;
}

static void stub_push_wheel(int dy) {
    if (g_stub.queue_len >= 128u) {
        return;
    }
    SDL_Event *ev = &g_stub.queue[g_stub.queue_len++];
    memset(ev, 0, sizeof(*ev));
    ev->type    = SDL_MOUSEWHEEL;
    ev->wheel.y = dy;
}

static void stub_push_quit(void) {
    if (g_stub.queue_len >= 128u) {
        return;
    }
    SDL_Event *ev = &g_stub.queue[g_stub.queue_len++];
    memset(ev, 0, sizeof(*ev));
    ev->type = SDL_QUIT;
}

int SDL_Init(Uint32 flags) {
    (void)flags;
    g_stub.init_calls++;
    return 0;
}

void SDL_Quit(void) {
    g_stub.quit_calls++;
}

const char *SDL_GetError(void) {
    return "sdl_stub_ok";
}

int SDL_SetHint(const char *name, const char *value) {
    (void)name;
    (void)value;
    return 1;
}

SDL_Window *SDL_CreateWindow(const char *title, int x, int y, int w, int h, Uint32 flags) {
    (void)x;
    (void)y;
    SDL_Window *win = (SDL_Window *)calloc(1u, sizeof(SDL_Window));
    if (win == NULL) {
        return NULL;
    }
    if (title != NULL) {
        snprintf(win->title, sizeof(win->title), "%s", title);
    }
    win->w     = w;
    win->h     = h;
    win->flags = flags;
    g_stub.live_windows++;
    g_stub.last_window = win;
    return win;
}

void SDL_DestroyWindow(SDL_Window *window) {
    if (window == NULL) {
        return;
    }
    if (g_stub.last_window == window) {
        g_stub.last_window = NULL;
    }
    g_stub.live_windows--;
    free(window);
}

void SDL_SetWindowTitle(SDL_Window *window, const char *title) {
    if (window != NULL && title != NULL) {
        snprintf(window->title, sizeof(window->title), "%s", title);
    }
}

void SDL_GetWindowSize(SDL_Window *window, int *w, int *h) {
    if (window == NULL) {
        return;
    }
    if (w != NULL) *w = window->w;
    if (h != NULL) *h = window->h;
}

SDL_Renderer *SDL_CreateRenderer(SDL_Window *window, int index, Uint32 flags) {
    (void)index;
    SDL_Renderer *ren = (SDL_Renderer *)calloc(1u, sizeof(SDL_Renderer));
    if (ren == NULL) {
        return NULL;
    }
    ren->window = window;
    ren->flags  = flags;
    g_stub.live_renderers++;
    return ren;
}

void SDL_DestroyRenderer(SDL_Renderer *renderer) {
    if (renderer == NULL) {
        return;
    }
    g_stub.live_renderers--;
    free(renderer);
}

SDL_Texture *SDL_CreateTexture(SDL_Renderer *renderer, Uint32 format, int access, int w, int h) {
    (void)renderer;
    if (w <= 0 || h <= 0) {
        return NULL;
    }
    SDL_Texture *tex = (SDL_Texture *)calloc(1u, sizeof(SDL_Texture));
    if (tex == NULL) {
        return NULL;
    }
    tex->pixels = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (tex->pixels == NULL) {
        free(tex);
        return NULL;
    }
    tex->format = format;
    tex->access = access;
    tex->w      = w;
    tex->h      = h;
    g_stub.live_textures++;
    g_stub.last_texture = tex;
    return tex;
}

void SDL_DestroyTexture(SDL_Texture *texture) {
    if (texture == NULL) {
        return;
    }
    if (g_stub.last_texture == texture) {
        g_stub.last_texture = NULL;
    }
    g_stub.live_textures--;
    free(texture->pixels);
    free(texture);
}

int SDL_UpdateTexture(SDL_Texture *texture, const SDL_Rect *rect, const void *pixels, int pitch) {
    if (texture == NULL || pixels == NULL || rect != NULL || pitch < texture->w * 4) {
        return -1;
    }
    const uint8_t *src = (const uint8_t *)pixels;
    for (int y = 0; y < texture->h; y++) {
        memcpy(texture->pixels + (size_t)y * (size_t)texture->w,
               src + (size_t)y * (size_t)pitch,
               (size_t)texture->w * sizeof(uint32_t));
    }
    g_stub.update_calls++;
    return 0;
}

int SDL_RenderClear(SDL_Renderer *renderer) {
    (void)renderer;
    return 0;
}

int SDL_RenderCopy(SDL_Renderer *renderer, SDL_Texture *texture,
                   const SDL_Rect *srcrect, const SDL_Rect *dstrect) {
    (void)renderer;
    (void)texture;
    (void)srcrect;
    (void)dstrect;
    return 0;
}

void SDL_RenderPresent(SDL_Renderer *renderer) {
    (void)renderer;
    g_stub.present_calls++;
}

int SDL_WaitEvent(SDL_Event *event) {
    if (g_stub.on_wait != NULL) {
        g_stub.on_wait(g_stub.wait_step, g_stub.hook_ctx);
    }
    g_stub.wait_step++;
    if (event == NULL || g_stub.queue_pos >= g_stub.queue_len) {
        return 0;
    }
    *event = g_stub.queue[g_stub.queue_pos++];
    return 1;
}

int SDL_PollEvent(SDL_Event *event) {
    if (event == NULL || g_stub.queue_pos >= g_stub.queue_len) {
        return 0;
    }
    *event = g_stub.queue[g_stub.queue_pos++];
    return 1;
}

/* -------------------------------------------------------------------------
 * Frame pixel analysis helpers
 * ------------------------------------------------------------------------- */
typedef struct {
    uint64_t hash;
    size_t   total;
    size_t   black_count;     /* 0xFF000000 */
    size_t   white_count;     /* 0xFFFFFFFF */
    size_t   mid_gray_count;  /* strictly between black and white */
    size_t   non_i4_count;    /* gray not divisible by 17 */
    size_t   non_gray_rgb;    /* R != G or G != B or A != 0xFF */
} frame_stats_t;

static frame_stats_t analyze_current_texture(void) {
    frame_stats_t st;
    memset(&st, 0, sizeof(st));
    const SDL_Texture *tex = g_stub.last_texture;
    if (tex == NULL || tex->pixels == NULL) {
        return st;
    }
    uint64_t h = 1469598103934665603ULL;
    size_t n = (size_t)tex->w * (size_t)tex->h;
    st.total = n;
    for (size_t i = 0u; i < n; i++) {
        uint32_t px = tex->pixels[i];
        h ^= (uint64_t)px;
        h *= 1099511628211ULL;

        uint32_t a = (px >> 24) & 0xFFu;
        uint32_t r = (px >> 16) & 0xFFu;
        uint32_t g = (px >> 8)  & 0xFFu;
        uint32_t b = px & 0xFFu;
        if (a != 0xFFu || r != g || g != b) {
            st.non_gray_rgb++;
        }
        if (px == 0xFF000000u) {
            st.black_count++;
        } else if (px == 0xFFFFFFFFu) {
            st.white_count++;
        } else {
            st.mid_gray_count++;
        }
        if ((b % 17u) != 0u) {
            st.non_i4_count++;
        }
    }
    st.hash = h;
    return st;
}

/* -------------------------------------------------------------------------
 * Test 1: CLI --help & error argument validation
 * ------------------------------------------------------------------------- */
static void test_cli_help_and_arg_validation(void) {
    stub_reset(NULL, NULL);
    char *argv_help[] = { "ikb-reader", "--help", NULL };
    int rc = ikb_sdl_reader_main(2, argv_help);
    CHECK(rc == 0);
    CHECK(g_stub.init_calls == 0);

    char *argv_empty[] = { "ikb-reader", NULL };
    rc = ikb_sdl_reader_main(1, argv_empty);
    CHECK(rc == 1);

    char book_path[512];
    snprintf(book_path, sizeof(book_path), "%s/sample_book.ikb", IKB_TESTDATA_DIR);

    char *argv_bad_fmt[] = { "ikb-reader", book_path, "--fmt", "rgb565", NULL };
    rc = ikb_sdl_reader_main(4, argv_bad_fmt);
    CHECK(rc == 1);

    char *argv_bad_scale[] = { "ikb-reader", book_path, "--scale", "-1.0", NULL };
    rc = ikb_sdl_reader_main(4, argv_bad_scale);
    CHECK(rc == 1);
}

/* -------------------------------------------------------------------------
 * Test 2: Full interactive scripted verification on sample_book.ikb
 * Exercises all 7 interactive features from design.md §9.2:
 *   1. Left/Right/Space & scaled mouse left/right 1/3 page turning
 *   2. 'T' multi-level TOC overlay + Down selection + Enter & mouse jump
 *   3. '+ / -' dynamic font size x3 zoom roundtrip (non-drifting anchor)
 *   4. 'I' 4-mode image display cycle
 *   5. 'N' page footnotes overlay + Esc close
 *   6. 'B' L8 / I4 / I1 bit-depth cycle (strict binary verification on I1)
 *   7. 'G' debug layout boxes & bottom timing HUD bar
 * ------------------------------------------------------------------------- */
typedef struct {
    bool     failed;
    uint64_t hash_ch0_p0;
    uint64_t hash_ch1_p0;
    uint64_t hash_zoom1;
    uint64_t hash_zoom2;
    uint64_t hash_zoom3;
    uint64_t hash_img_inl;
    uint64_t hash_img_alt;
    uint64_t hash_img_hid;
    uint64_t hash_toc0;
    uint64_t hash_toc1;
    uint64_t hash_toc2;
} book_flow_ctx_t;

#define FLOW_ASSERT(ctx_ptr, cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FLOW_FAIL [step=%u %s:%d]: %s (title='%s')\n", \
                wait_step, __FILE__, __LINE__, #cond, \
                g_stub.last_window ? g_stub.last_window->title : ""); \
        (ctx_ptr)->failed = true; \
        return; \
    } \
} while (0)

static void inspect_book_flow_step(uint32_t wait_step, void *raw_ctx) {
    book_flow_ctx_t *c = (book_flow_ctx_t *)raw_ctx;
    if (c->failed) {
        return;
    }

    FLOW_ASSERT(c, g_stub.last_window != NULL);
    FLOW_ASSERT(c, g_stub.last_texture != NULL);
    /* Viewport = 420x760, scale = 0.75 -> Window = 315x570 */
    FLOW_ASSERT(c, g_stub.last_window->w == 315 && g_stub.last_window->h == 570);
    FLOW_ASSERT(c, g_stub.last_texture->w == 420 && g_stub.last_texture->h == 760);

    frame_stats_t st = analyze_current_texture();
    FLOW_ASSERT(c, st.total == 420u * 760u);
    FLOW_ASSERT(c, st.non_gray_rgb == 0u);
    FLOW_ASSERT(c, st.black_count > 0u && st.white_count > 0u);

    const char *title = g_stub.last_window->title;

    switch (wait_step) {
        case 0u:
            /* Initial render: sample_book.ikb Ch 1/4, I4 default, 18px */
            FLOW_ASSERT(c, strstr(title, "InkBook") != NULL);
            FLOW_ASSERT(c, strstr(title, "Ch 1/4") != NULL);
            FLOW_ASSERT(c, strstr(title, "| I4 | 18px | img:ALL") != NULL);
            FLOW_ASSERT(c, st.non_i4_count == 0u);
            c->hash_ch0_p0 = st.hash;
            break;

        case 1u:
            /* After Right arrow: cross-chapter into Ch 2/4 (rich_illustrated) */
            FLOW_ASSERT(c, strstr(title, "Ch 2/4") != NULL);
            FLOW_ASSERT(c, st.hash != c->hash_ch0_p0);
            FLOW_ASSERT(c, st.non_i4_count == 0u);
            c->hash_ch1_p0 = st.hash;
            break;

        case 2u:
            /* After Left arrow: back to Ch 1/4 */
            FLOW_ASSERT(c, strstr(title, "Ch 1/4") != NULL);
            FLOW_ASSERT(c, st.hash == c->hash_ch0_p0);
            break;

        case 3u:
            /* After mouse click right 1/3 (x=260 in 315px window): Ch 2/4 */
            FLOW_ASSERT(c, strstr(title, "Ch 2/4") != NULL);
            FLOW_ASSERT(c, st.hash == c->hash_ch1_p0);
            break;

        case 4u:
            /* After mouse click left 1/3 (x=40 in 315px window): Ch 1/4 */
            FLOW_ASSERT(c, strstr(title, "Ch 1/4") != NULL);
            FLOW_ASSERT(c, st.hash == c->hash_ch0_p0);
            break;

        case 5u:
            /* After Space: back on Ch 2/4 for rich content tests */
            FLOW_ASSERT(c, strstr(title, "Ch 2/4") != NULL);
            FLOW_ASSERT(c, st.hash == c->hash_ch1_p0);
            break;

        case 6u:
            /* Zoom +1 (20px) */
            FLOW_ASSERT(c, strstr(title, "| 20px |") != NULL);
            FLOW_ASSERT(c, st.hash != c->hash_ch1_p0);
            c->hash_zoom1 = st.hash;
            break;

        case 7u:
            /* Zoom +2 (22px via '=') */
            FLOW_ASSERT(c, strstr(title, "| 22px |") != NULL);
            FLOW_ASSERT(c, st.hash != c->hash_zoom1);
            c->hash_zoom2 = st.hash;
            break;

        case 8u:
            /* Zoom +3 (24px via KP_PLUS) */
            FLOW_ASSERT(c, strstr(title, "| 24px |") != NULL);
            FLOW_ASSERT(c, st.hash != c->hash_zoom2);
            c->hash_zoom3 = st.hash;
            break;

        case 9u:
            /* Zoom -1 (22px) */
            FLOW_ASSERT(c, strstr(title, "| 22px |") != NULL);
            FLOW_ASSERT(c, st.hash == c->hash_zoom2);
            break;

        case 10u:
            /* Zoom -2 (20px) */
            FLOW_ASSERT(c, strstr(title, "| 20px |") != NULL);
            FLOW_ASSERT(c, st.hash == c->hash_zoom1);
            break;

        case 11u:
            /* Zoom -3 (18px via KP_MINUS) -> non-drifting anchor matches bit-for-bit! */
            FLOW_ASSERT(c, strstr(title, "| 18px |") != NULL);
            FLOW_ASSERT(c, st.hash == c->hash_ch1_p0);
            break;

        case 12u:
            /* 'I' #1 -> INLINE_ONLY */
            FLOW_ASSERT(c, strstr(title, "img:INLINE") != NULL);
            FLOW_ASSERT(c, st.hash != c->hash_ch1_p0);
            c->hash_img_inl = st.hash;
            break;

        case 13u:
            /* 'I' #2 -> ALT_ONLY */
            FLOW_ASSERT(c, strstr(title, "img:ALT") != NULL);
            FLOW_ASSERT(c, st.hash != c->hash_img_inl);
            c->hash_img_alt = st.hash;
            break;

        case 14u:
            /* 'I' #3 -> HIDDEN */
            FLOW_ASSERT(c, strstr(title, "img:HIDDEN") != NULL);
            FLOW_ASSERT(c, st.hash != c->hash_img_alt);
            c->hash_img_hid = st.hash;
            break;

        case 15u:
            /* 'I' #4 -> ALL restored bit-for-bit */
            FLOW_ASSERT(c, strstr(title, "img:ALL") != NULL);
            FLOW_ASSERT(c, st.hash == c->hash_ch1_p0);
            break;

        case 16u:
            /* 'B' #1 (from I4 -> I1): strictly binary 0xFF000000 and 0xFFFFFFFF ONLY! */
            FLOW_ASSERT(c, strstr(title, "| I1 |") != NULL);
            FLOW_ASSERT(c, st.mid_gray_count == 0u);
            FLOW_ASSERT(c, st.black_count + st.white_count == st.total);
            break;

        case 17u:
            /* 'B' #2 (from I1 -> L8): contains intermediate grayscale pixels */
            FLOW_ASSERT(c, strstr(title, "| L8 |") != NULL);
            FLOW_ASSERT(c, st.mid_gray_count > 0u);
            break;

        case 18u:
            /* 'B' #3 (from L8 -> I4): 16-level grays restored bit-for-bit */
            FLOW_ASSERT(c, strstr(title, "| I4 |") != NULL);
            FLOW_ASSERT(c, st.non_i4_count == 0u);
            FLOW_ASSERT(c, st.hash == c->hash_ch1_p0);
            break;

        case 19u: {
            /* 'G' #1: Debug layout boxes + bottom timing HUD bar active */
            FLOW_ASSERT(c, st.hash != c->hash_ch1_p0);
            size_t hud_dark = 0u;
            size_t hud_text = 0u;
            const SDL_Texture *tex = g_stub.last_texture;
            for (int y = tex->h - 32; y < tex->h; y++) {
                for (int x = 0; x < tex->w; x++) {
                    uint32_t g = tex->pixels[(size_t)y * (size_t)tex->w + (size_t)x] & 0xFFu;
                    if (g == 0x1Cu) {
                        hud_dark++;
                    } else if (g >= 0xC0u) {
                        hud_text++;
                    }
                }
            }
            FLOW_ASSERT(c, hud_dark > 500u);
            FLOW_ASSERT(c, hud_text > 50u);
            break;
        }

        case 20u:
            /* 'G' #2: Debug HUD toggled off -> clean page restored */
            FLOW_ASSERT(c, st.hash == c->hash_ch1_p0);
            break;

        case 21u:
            /* 'N': Page footnotes modal open on Ch 2/4 */
            FLOW_ASSERT(c, st.hash != c->hash_ch1_p0);
            FLOW_ASSERT(c, st.mid_gray_count > 1000u); /* dimmed backdrop + shadow */
            break;

        case 22u:
            /* 'Esc': closes footnotes modal without exiting! */
            FLOW_ASSERT(c, st.hash == c->hash_ch1_p0);
            break;

        case 23u:
            /* 'T': Multi-level TOC modal open */
            FLOW_ASSERT(c, st.hash != c->hash_ch1_p0);
            c->hash_toc0 = st.hash;
            break;

        case 24u:
            /* Down arrow in TOC: moves selection highlight */
            FLOW_ASSERT(c, st.hash != c->hash_toc0);
            c->hash_toc1 = st.hash;
            break;

        case 25u:
            /* Down arrow again in TOC: moves selection to Ch 4 entry */
            FLOW_ASSERT(c, st.hash != c->hash_toc1);
            c->hash_toc2 = st.hash;
            break;

        case 26u:
            /* Enter in TOC: closes TOC and jumps to Ch 4/4! */
            FLOW_ASSERT(c, strstr(title, "Ch 4/4") != NULL);
            FLOW_ASSERT(c, st.hash != c->hash_ch1_p0 && st.hash != c->hash_toc2);
            break;

        case 27u:
            /* 'T' again: opens TOC from Ch 4/4 */
            FLOW_ASSERT(c, st.hash != c->hash_ch0_p0);
            break;

        case 28u:
            /* Mouse click on first TOC row -> jumps back to Ch 1/4! */
            FLOW_ASSERT(c, strstr(title, "Ch 1/4") != NULL);
            FLOW_ASSERT(c, st.hash == c->hash_ch0_p0);
            break;

        default:
            break;
    }
}

static void test_book_full_interactive_flow(void) {
    book_flow_ctx_t fctx;
    memset(&fctx, 0, sizeof(fctx));
    stub_reset(inspect_book_flow_step, &fctx);

    /* 0..4: Page turning via keys & scaled mouse clicks */
    stub_push_key(SDLK_RIGHT);
    stub_push_key(SDLK_LEFT);
    stub_push_click(260, 280, SDL_BUTTON_LEFT); /* right 1/3 of 315px window */
    stub_push_click(40,  280, SDL_BUTTON_LEFT); /* left 1/3 of 315px window */
    stub_push_key(SDLK_SPACE);

    /* 5..10: Zoom + x3 then - x3 roundtrip */
    stub_push_key(SDLK_PLUS);
    stub_push_key(SDLK_EQUALS);
    stub_push_key(SDLK_KP_PLUS);
    stub_push_key(SDLK_MINUS);
    stub_push_key(SDLK_MINUS);
    stub_push_key(SDLK_KP_MINUS);

    /* 11..14: Image mode cycle x4 */
    stub_push_key(SDLK_i);
    stub_push_key(SDLK_i);
    stub_push_key(SDLK_i);
    stub_push_key(SDLK_i);

    /* 15..17: Framebuffer bit-depth cycle x3 (I4 -> I1 -> L8 -> I4) */
    stub_push_key(SDLK_b);
    stub_push_key(SDLK_b);
    stub_push_key(SDLK_b);

    /* 18..19: Debug layout boxes & timing HUD toggle */
    stub_push_key(SDLK_g);
    stub_push_key(SDLK_g);

    /* 20..21: Footnotes overlay open + Esc close */
    stub_push_key(SDLK_n);
    stub_push_key(SDLK_ESCAPE);

    /* 22..25: TOC overlay open + Down x2 + Enter jump */
    stub_push_key(SDLK_t);
    stub_push_key(SDLK_DOWN);
    stub_push_key(SDLK_DOWN);
    stub_push_key(SDLK_RETURN);

    /* 26..27: TOC overlay open + mouse click on first row (Ch 1/4) */
    stub_push_key(SDLK_t);
    /* In 420x760 viewport (315x570 window), first TOC row is around vy ~ 114 -> wy ~ 85 */
    stub_push_click(157, 85, SDL_BUTTON_LEFT);

    /* 28: Quit via 'Q' */
    stub_push_key(SDLK_q);

    char book_path[512];
    snprintf(book_path, sizeof(book_path), "%s/sample_book.ikb", IKB_TESTDATA_DIR);
    char *argv[] = {
        "ikb-reader", book_path,
        "--width", "420",
        "--height", "760",
        "--size", "18",
        "--scale", "0.75",
        NULL
    };

    int rc = ikb_sdl_reader_main(10, argv);
    CHECK(rc == 0);
    CHECK(!fctx.failed);
    CHECK(g_stub.wait_step == 29u);
    CHECK(g_stub.init_calls == 1 && g_stub.quit_calls == 1);
    CHECK(g_stub.live_windows == 0);
    CHECK(g_stub.live_renderers == 0);
    CHECK(g_stub.live_textures == 0);
}

/* -------------------------------------------------------------------------
 * Test 3: Standalone .ikc opening, "No TOC" / "No Footnotes" cards, wheel & Esc quit
 * ------------------------------------------------------------------------- */
typedef struct {
    bool     failed;
    uint64_t base_hash;
} ikc_flow_ctx_t;

static void inspect_rich_ikc_step(uint32_t wait_step, void *raw_ctx) {
    ikc_flow_ctx_t *c = (ikc_flow_ctx_t *)raw_ctx;
    if (c->failed) {
        return;
    }
    frame_stats_t st = analyze_current_texture();
    const char *title = g_stub.last_window ? g_stub.last_window->title : "";

    switch (wait_step) {
        case 0u:
            FLOW_ASSERT(c, strstr(title, "rich_illustrated.ikc") != NULL);
            FLOW_ASSERT(c, strstr(title, "Ch 1/1") != NULL);
            FLOW_ASSERT(c, strstr(title, "| L8 |") != NULL);
            c->base_hash = st.hash;
            break;
        case 1u:
            /* 'T' on standalone .ikc shows "无目录 / No TOC" modal */
            FLOW_ASSERT(c, st.hash != c->base_hash);
            break;
        case 2u:
            /* 'T' again closes "No TOC" modal */
            FLOW_ASSERT(c, st.hash == c->base_hash);
            break;
        case 3u:
            /* 'B' #1: L8 -> I4 */
            FLOW_ASSERT(c, strstr(title, "| I4 |") != NULL);
            FLOW_ASSERT(c, st.non_i4_count == 0u);
            break;
        case 4u:
            /* 'B' #2: I4 -> I1 (strict binary check!) */
            FLOW_ASSERT(c, strstr(title, "| I1 |") != NULL);
            FLOW_ASSERT(c, st.mid_gray_count == 0u);
            break;
        case 5u:
            /* 'B' #3: I1 -> L8 */
            FLOW_ASSERT(c, strstr(title, "| L8 |") != NULL);
            FLOW_ASSERT(c, st.hash == c->base_hash);
            break;
        default:
            break;
    }
}

static void inspect_minimal_ikc_step(uint32_t wait_step, void *raw_ctx) {
    ikc_flow_ctx_t *c = (ikc_flow_ctx_t *)raw_ctx;
    if (c->failed) {
        return;
    }
    frame_stats_t st = analyze_current_texture();
    switch (wait_step) {
        case 0u:
            c->base_hash = st.hash;
            break;
        case 1u:
            /* 'N' on minimal.ikc (0 footnotes) shows "本页无脚注" card */
            FLOW_ASSERT(c, st.hash != c->base_hash);
            break;
        case 2u:
            /* 'Esc' closes modal and restores base page */
            FLOW_ASSERT(c, st.hash == c->base_hash);
            break;
        default:
            break;
    }
}

static void test_standalone_ikc_and_empty_modals(void) {
    /* Part A: rich_illustrated.ikc with --fmt l8 and Esc quit */
    ikc_flow_ctx_t rctx;
    memset(&rctx, 0, sizeof(rctx));
    stub_reset(inspect_rich_ikc_step, &rctx);

    stub_push_key(SDLK_t);
    stub_push_key(SDLK_t);
    stub_push_key(SDLK_b);
    stub_push_key(SDLK_b);
    stub_push_key(SDLK_b);
    stub_push_wheel(-1);
    stub_push_wheel(1);
    stub_push_key(SDLK_ESCAPE); /* no modal active -> exits cleanly */

    char rich_path[512];
    snprintf(rich_path, sizeof(rich_path), "%s/rich_illustrated.ikc", IKB_TESTDATA_DIR);
    char *argv_rich[] = {
        "ikb-reader", rich_path,
        "--width", "320",
        "--height", "400",
        "--size", "20",
        "--fmt", "l8",
        NULL
    };

    int rc = ikb_sdl_reader_main(10, argv_rich);
    CHECK(rc == 0);
    CHECK(!rctx.failed);
    CHECK(g_stub.live_windows == 0 && g_stub.live_renderers == 0 && g_stub.live_textures == 0);

    /* Part B: minimal.ikc with 0 footnotes + SDL_QUIT */
    ikc_flow_ctx_t mctx;
    memset(&mctx, 0, sizeof(mctx));
    stub_reset(inspect_minimal_ikc_step, &mctx);

    stub_push_key(SDLK_n);
    stub_push_key(SDLK_ESCAPE);
    stub_push_quit();

    char min_path[512];
    snprintf(min_path, sizeof(min_path), "%s/minimal.ikc", IKB_TESTDATA_DIR);
    char *argv_min[] = {
        "ikb-reader", min_path,
        "--width", "320",
        "--height", "240",
        "--size", "20",
        NULL
    };

    rc = ikb_sdl_reader_main(8, argv_min);
    CHECK(rc == 0);
    CHECK(!mctx.failed);
    CHECK(g_stub.live_windows == 0 && g_stub.live_renderers == 0 && g_stub.live_textures == 0);
}

/* -------------------------------------------------------------------------
 * Test 4: TTF font loading (when system font exists) & graceful fallback to builtin
 * ------------------------------------------------------------------------- */
static void test_font_ttf_and_builtin_fallback(void) {
    char min_path[512];
    snprintf(min_path, sizeof(min_path), "%s/minimal.ikc", IKB_TESTDATA_DIR);

    /* Fallback path when --font points to missing file */
    stub_reset(NULL, NULL);
    stub_push_key(SDLK_g);
    stub_push_key(SDLK_q);
    char *argv_fb[] = {
        "ikb-reader", min_path,
        "--font", "/nonexistent_dir/missing_font.ttf",
        "--width", "240",
        "--height", "240",
        NULL
    };
    int rc = ikb_sdl_reader_main(8, argv_fb);
    CHECK(rc == 0);
    CHECK(g_stub.present_calls == 2);
    CHECK(g_stub.live_windows == 0 && g_stub.live_renderers == 0 && g_stub.live_textures == 0);

    /* Optional real single-file TTF test if present on host OS */
    const char *candidates[] = {
        "/System/Library/Fonts/Supplemental/Arial.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        NULL
    };
    const char *found_ttf = NULL;
    for (size_t i = 0u; candidates[i] != NULL; i++) {
        FILE *fp = fopen(candidates[i], "rb");
        if (fp != NULL) {
            fclose(fp);
            found_ttf = candidates[i];
            break;
        }
    }
    if (found_ttf != NULL) {
        stub_reset(NULL, NULL);
        stub_push_key(SDLK_g);
        stub_push_key(SDLK_t);
        stub_push_key(SDLK_ESCAPE);
        stub_push_key(SDLK_n);
        stub_push_key(SDLK_q);

        char book_path[512];
        snprintf(book_path, sizeof(book_path), "%s/sample_book.ikb", IKB_TESTDATA_DIR);
        char *argv_ttf[] = {
            "ikb-reader", book_path,
            "--font", (char *)found_ttf,
            "--chapter", "1",
            "--page", "0",
            "--width", "360",
            "--height", "480",
            NULL
        };
        rc = ikb_sdl_reader_main(12, argv_ttf);
        CHECK(rc == 0);
        CHECK(g_stub.present_calls >= 5);
        CHECK(g_stub.live_windows == 0 && g_stub.live_renderers == 0 && g_stub.live_textures == 0);
    }
}

int main(void) {
    printf("Running test_sdl_reader...\n");
    RUN_TEST(test_cli_help_and_arg_validation);
    RUN_TEST(test_book_full_interactive_flow);
    RUN_TEST(test_standalone_ikc_and_empty_modals);
    RUN_TEST(test_font_ttf_and_builtin_fallback);

    if (g_tests_failed != 0) {
        fprintf(stderr, "%d / %d tests FAILED\n", g_tests_failed, g_tests_run);
        return 1;
    }
    printf("All %d test_sdl_reader suites passed.\n", g_tests_run);
    return 0;
}
