#ifndef IKB_APP_FONT_BUILTIN_H
#define IKB_APP_FONT_BUILTIN_H

#include "reader/rd_font.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RD_BUILTIN_MAX_FACES     32u
#define RD_BUILTIN_MAX_GLYPH_DIM 128u
#define RD_BUILTIN_BMP_CAP       (RD_BUILTIN_MAX_GLYPH_DIM * (RD_BUILTIN_MAX_GLYPH_DIM / 8u))

typedef struct rd_builtin_font_s rd_builtin_font_t;

typedef struct {
    rd_builtin_font_t *owner;
    uint16_t           size_px;
    rd_face_t          face;
} rd_builtin_face_slot_t;

struct rd_builtin_font_s {
    rd_builtin_face_slot_t slots[RD_BUILTIN_MAX_FACES];
    uint32_t               slot_count;
    uint8_t                glyph_buf[RD_BUILTIN_BMP_CAP];
};

void rd_builtin_font_init(rd_builtin_font_t *bf, rd_font_t *out_font);

/* Helper exposed so TTF adapter can fall back cleanly for missing glyphs */
bool    rd_builtin_render_glyph_at_size(uint32_t codepoint, uint16_t size_px,
                                        uint8_t *dst_buf, size_t dst_cap,
                                        rd_glyph_t *out_glyph);
int16_t rd_builtin_measure_at_size(uint32_t codepoint, uint16_t size_px);

#ifdef __cplusplus
}
#endif

#endif /* IKB_APP_FONT_BUILTIN_H */
