#ifndef IKB_TEST_SDL_STUB_H
#define IKB_TEST_SDL_STUB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Minimal pure-C11 SDL2 API surface for headless testing of ikb-reader
 * Signatures and constants match official SDL2 headers.
 * ------------------------------------------------------------------------- */
typedef uint8_t  Uint8;
typedef uint16_t Uint16;
typedef uint32_t Uint32;
typedef int32_t  Sint32;
typedef Sint32   SDL_Keycode;

#define SDL_INIT_VIDEO              0x00000020u

#define SDL_WINDOWPOS_CENTERED      0x2FFF0000
#define SDL_WINDOW_SHOWN            0x00000004u
#define SDL_WINDOW_RESIZABLE        0x00000020u
#define SDL_WINDOW_ALLOW_HIGHDPI    0x00002000u

#define SDL_RENDERER_SOFTWARE       0x00000001u
#define SDL_RENDERER_ACCELERATED    0x00000002u
#define SDL_RENDERER_PRESENTVSYNC   0x00000004u

#define SDL_TEXTUREACCESS_STREAMING 1
#define SDL_PIXELFORMAT_ARGB8888    0x16362004u

#define SDL_HINT_RENDER_SCALE_QUALITY "SDL_RENDER_SCALE_QUALITY"

#define SDL_BUTTON_LEFT             1
#define SDL_BUTTON_MIDDLE           2
#define SDL_BUTTON_RIGHT            3

#define SDL_WINDOWEVENT_EXPOSED     3
#define SDL_WINDOWEVENT_RESIZED     5
#define SDL_WINDOWEVENT_SIZE_CHANGED 6

typedef struct SDL_Window   SDL_Window;
typedef struct SDL_Renderer SDL_Renderer;
typedef struct SDL_Texture  SDL_Texture;

typedef struct SDL_Rect {
    int x;
    int y;
    int w;
    int h;
} SDL_Rect;

typedef enum {
    SDL_QUIT            = 0x100,
    SDL_WINDOWEVENT     = 0x200,
    SDL_KEYDOWN         = 0x300,
    SDL_KEYUP           = 0x301,
    SDL_MOUSEBUTTONDOWN = 0x401,
    SDL_MOUSEBUTTONUP   = 0x402,
    SDL_MOUSEWHEEL      = 0x403
} SDL_EventType;

enum {
    SDLK_RETURN   = '\r',
    SDLK_ESCAPE   = '\033',
    SDLK_SPACE    = ' ',
    SDLK_PLUS     = '+',
    SDLK_MINUS    = '-',
    SDLK_EQUALS   = '=',
    SDLK_b        = 'b',
    SDLK_g        = 'g',
    SDLK_i        = 'i',
    SDLK_n        = 'n',
    SDLK_q        = 'q',
    SDLK_t        = 't',
    SDLK_RIGHT    = 0x4000004F,
    SDLK_LEFT     = 0x40000050,
    SDLK_DOWN     = 0x40000051,
    SDLK_UP       = 0x40000052,
    SDLK_HOME     = 0x4000004A,
    SDLK_PAGEUP   = 0x4000004B,
    SDLK_END      = 0x4000004D,
    SDLK_PAGEDOWN = 0x4000004E,
    SDLK_KP_MINUS = 0x40000056,
    SDLK_KP_PLUS  = 0x40000057,
    SDLK_KP_ENTER = 0x40000058
};

typedef struct SDL_Keysym {
    SDL_Keycode sym;
    Uint16      mod;
} SDL_Keysym;

typedef struct SDL_WindowEvent {
    Uint32 type;
    Uint32 timestamp;
    Uint32 windowID;
    Uint8  event;
    Sint32 data1;
    Sint32 data2;
} SDL_WindowEvent;

typedef struct SDL_KeyboardEvent {
    Uint32     type;
    Uint32     timestamp;
    Uint32     windowID;
    Uint8      state;
    Uint8      repeat;
    SDL_Keysym keysym;
} SDL_KeyboardEvent;

typedef struct SDL_MouseButtonEvent {
    Uint32 type;
    Uint32 timestamp;
    Uint32 windowID;
    Uint32 which;
    Uint8  button;
    Uint8  state;
    Uint8  clicks;
    Sint32 x;
    Sint32 y;
} SDL_MouseButtonEvent;

typedef struct SDL_MouseWheelEvent {
    Uint32 type;
    Uint32 timestamp;
    Uint32 windowID;
    Uint32 which;
    Sint32 x;
    Sint32 y;
    Uint32 direction;
} SDL_MouseWheelEvent;

typedef union SDL_Event {
    Uint32               type;
    SDL_WindowEvent      window;
    SDL_KeyboardEvent    key;
    SDL_MouseButtonEvent button;
    SDL_MouseWheelEvent  wheel;
} SDL_Event;

int           SDL_Init(Uint32 flags);
void          SDL_Quit(void);
const char   *SDL_GetError(void);
int           SDL_SetHint(const char *name, const char *value);

SDL_Window   *SDL_CreateWindow(const char *title, int x, int y, int w, int h, Uint32 flags);
void          SDL_DestroyWindow(SDL_Window *window);
void          SDL_SetWindowTitle(SDL_Window *window, const char *title);
void          SDL_GetWindowSize(SDL_Window *window, int *w, int *h);

SDL_Renderer *SDL_CreateRenderer(SDL_Window *window, int index, Uint32 flags);
void          SDL_DestroyRenderer(SDL_Renderer *renderer);

SDL_Texture  *SDL_CreateTexture(SDL_Renderer *renderer, Uint32 format, int access, int w, int h);
void          SDL_DestroyTexture(SDL_Texture *texture);
int           SDL_UpdateTexture(SDL_Texture *texture, const SDL_Rect *rect, const void *pixels, int pitch);

int           SDL_RenderClear(SDL_Renderer *renderer);
int           SDL_RenderCopy(SDL_Renderer *renderer, SDL_Texture *texture,
                             const SDL_Rect *srcrect, const SDL_Rect *dstrect);
void          SDL_RenderPresent(SDL_Renderer *renderer);

int           SDL_WaitEvent(SDL_Event *event);
int           SDL_PollEvent(SDL_Event *event);

#ifdef __cplusplus
}
#endif

#endif /* IKB_TEST_SDL_STUB_H */
