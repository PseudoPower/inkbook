#include "image_stb.h"

#include <limits.h>
#include <stdlib.h>

#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

static inline uint8_t composite_over_white(uint8_t c, uint8_t a) {
    uint32_t v = (uint32_t)c * (uint32_t)a + 255u * (255u - (uint32_t)a);
    return (uint8_t)((v + 127u) / 255u);
}

static inline uint8_t rgb_to_bt601_l8(uint8_t r, uint8_t g, uint8_t b) {
    return (uint8_t)((77u * (uint32_t)r + 150u * (uint32_t)g + 29u * (uint32_t)b + 128u) >> 8);
}

static ikb_err_t stb_decode_l8(void *ctx, const ikb_image_info_t *info,
                               const uint8_t *blob, size_t blob_len,
                               uint16_t want_w, uint16_t want_h,
                               rd_bitmap_t *out) {
    (void)ctx;
    (void)info;
    (void)want_w;
    (void)want_h;

    if (blob == NULL || blob_len == 0u || blob_len > (size_t)INT_MAX || out == NULL) {
        return IKB_ERR_INVALID_ARG;
    }

    int w = 0;
    int h = 0;
    int comp = 0;
    stbi_uc *raw = stbi_load_from_memory(blob, (int)blob_len, &w, &h, &comp, 0);
    if (raw == NULL) {
        return IKB_ERR_FORMAT;
    }
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || comp < 1 || comp > 4) {
        stbi_image_free(raw);
        return IKB_ERR_FORMAT;
    }

    size_t npx = (size_t)w * (size_t)h;
    uint8_t *l8 = (uint8_t *)malloc(npx);
    if (l8 == NULL) {
        stbi_image_free(raw);
        return IKB_ERR_NOMEM;
    }

    if (comp == 1) {
        for (size_t i = 0u; i < npx; i++) {
            l8[i] = raw[i];
        }
    } else if (comp == 2) {
        for (size_t i = 0u; i < npx; i++) {
            l8[i] = composite_over_white(raw[i * 2u], raw[i * 2u + 1u]);
        }
    } else if (comp == 3) {
        for (size_t i = 0u; i < npx; i++) {
            l8[i] = rgb_to_bt601_l8(raw[i * 3u], raw[i * 3u + 1u], raw[i * 3u + 2u]);
        }
    } else {
        for (size_t i = 0u; i < npx; i++) {
            uint8_t a = raw[i * 4u + 3u];
            uint8_t r = composite_over_white(raw[i * 4u + 0u], a);
            uint8_t g = composite_over_white(raw[i * 4u + 1u], a);
            uint8_t b = composite_over_white(raw[i * 4u + 2u], a);
            l8[i] = rgb_to_bt601_l8(r, g, b);
        }
    }

    stbi_image_free(raw);
    out->pixels = l8;
    out->width  = (uint16_t)w;
    out->height = (uint16_t)h;
    out->stride = (uint16_t)w;
    return IKB_OK;
}

static void stb_release_l8(void *ctx, rd_bitmap_t *bmp) {
    (void)ctx;
    if (bmp != NULL) {
        free(bmp->pixels);
        bmp->pixels = NULL;
        bmp->width  = 0u;
        bmp->height = 0u;
        bmp->stride = 0u;
    }
}

void rd_stb_image_decoder_init(rd_image_decoder_t *out_decoder) {
    if (out_decoder == NULL) {
        return;
    }
    out_decoder->decode  = stb_decode_l8;
    out_decoder->release = stb_release_l8;
    out_decoder->ctx     = NULL;
}
