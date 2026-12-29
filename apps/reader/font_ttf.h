#ifndef IKB_APP_FONT_TTF_H
#define IKB_APP_FONT_TTF_H

#include "font_builtin.h"
#include "ikb/ikb_types.h"
#include "reader/rd_font.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RD_TTF_MAX_FACES       32u
#define RD_TTF_ADV_CACHE_SIZE  1024u
#define RD_TTF_GLYPH_CACHE_CAP 256u

typedef struct rd_ttf_font_s rd_ttf_font_t;

typedef struct {
    bool     valid;
    uint16_t size_px;
    uint32_t codepoint;
    int16_t  advance;
} rd_ttf_adv_entry_t;

typedef struct {
    bool     valid;
    uint16_t size_px;
    uint32_t codepoint;
    uint32_t lru_tick;
    uint16_t width;
    uint16_t height;
    int16_t  bearing_x;
    int16_t  bearing_y;
    int16_t  advance;
    uint8_t  is_a8;
    uint16_t stride;
    uint8_t *bitmap;
} rd_ttf_glyph_entry_t;

typedef struct {
    rd_ttf_font_t *owner;
    uint16_t       size_px;
    float          scale;
    rd_face_t      face;
} rd_ttf_face_slot_t;

struct rd_ttf_font_s {
    uint8_t             *ttf_data;
    size_t               ttf_size;
    bool                 owns_data;
    void                *stb_info; /* heap-allocated stbtt_fontinfo */
    int                  raw_ascent;
    int                  raw_descent;
    int                  raw_line_gap;

    rd_ttf_face_slot_t   faces[RD_TTF_MAX_FACES];
    uint32_t             face_count;

    rd_ttf_adv_entry_t   adv_cache[RD_TTF_ADV_CACHE_SIZE];
    rd_ttf_glyph_entry_t glyph_cache[RD_TTF_GLYPH_CACHE_CAP];
    uint32_t             lru_tick;

    uint8_t              fallback_bmp[RD_BUILTIN_BMP_CAP];
};

ikb_err_t rd_ttf_font_open_mem(rd_ttf_font_t *tf, const uint8_t *data, size_t size,
                               bool copy_data, rd_font_t *out_font);
ikb_err_t rd_ttf_font_open_file(rd_ttf_font_t *tf, const char *path, rd_font_t *out_font);
void      rd_ttf_font_close(rd_ttf_font_t *tf);

#ifdef __cplusplus
}
#endif

#endif /* IKB_APP_FONT_TTF_H */
