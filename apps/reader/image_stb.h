#ifndef IKB_APP_IMAGE_STB_H
#define IKB_APP_IMAGE_STB_H

#include "reader/rd_render.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize stb_image-backed JPEG/PNG -> perceptual BT.601 L8 decoder
 * (composites alpha over pure white 0xFF). */
void rd_stb_image_decoder_init(rd_image_decoder_t *out_decoder);

#ifdef __cplusplus
}
#endif

#endif /* IKB_APP_IMAGE_STB_H */
