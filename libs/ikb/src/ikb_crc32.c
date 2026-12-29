#include "ikb_internal.h"

const char *ikb_err_str(ikb_err_t err) {
    switch (err) {
        case IKB_OK:              return "IKB_OK";
        case IKB_ERR_INVALID_ARG: return "IKB_ERR_INVALID_ARG";
        case IKB_ERR_IO:          return "IKB_ERR_IO";
        case IKB_ERR_NOMEM:       return "IKB_ERR_NOMEM";
        case IKB_ERR_FORMAT:      return "IKB_ERR_FORMAT";
        case IKB_ERR_CRC:         return "IKB_ERR_CRC";
        case IKB_ERR_UNSUPPORTED: return "IKB_ERR_UNSUPPORTED";
        case IKB_ERR_NOT_FOUND:   return "IKB_ERR_NOT_FOUND";
        case IKB_ERR_ABORTED:     return "IKB_ERR_ABORTED";
        case IKB_ERR_LIMIT:       return "IKB_ERR_LIMIT";
        default:                  return "IKB_ERR_UNKNOWN";
    }
}

void ikb_limits_default(ikb_limits_t *out) {
    if (out == NULL) {
        return;
    }
    out->max_text_bytes      = IKB_DEFAULT_MAX_TEXT_BYTES;
    out->max_spans           = IKB_DEFAULT_MAX_SPANS;
    out->max_image_raw_bytes = IKB_DEFAULT_MAX_IMAGE_RAW_BYTES;
    out->max_meta_bytes      = IKB_DEFAULT_MAX_META_BYTES;
    out->max_toc_bytes       = IKB_DEFAULT_MAX_TOC_BYTES;
    out->max_chapters        = IKB_DEFAULT_MAX_CHAPTERS;
}

/* 16-entry nibble lookup table for IEEE 802.3 CRC-32 (0xEDB88320, 64 B) */
static const uint32_t k_crc32_nibble[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
    0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
    0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
};

uint32_t ikb_crc32_update(uint32_t crc, const void *data, size_t len) {
    if (data == NULL || len == 0u) {
        return crc;
    }
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; i++) {
        uint32_t b = (uint32_t)p[i];
        c = (c >> 4) ^ k_crc32_nibble[(c ^ b) & 0x0Fu];
        c = (c >> 4) ^ k_crc32_nibble[(c ^ (b >> 4)) & 0x0Fu];
    }
    return c ^ 0xFFFFFFFFu;
}

uint32_t ikb_crc32(const void *data, size_t len) {
    return ikb_crc32_update(0u, data, len);
}

static uint32_t gf2_matrix_times(const uint32_t *mat, uint32_t vec) {
    uint32_t sum = 0u;
    uint32_t idx = 0u;
    while (vec != 0u) {
        if ((vec & 1u) != 0u) {
            sum ^= mat[idx];
        }
        vec >>= 1;
        idx++;
    }
    return sum;
}

static void gf2_matrix_square(uint32_t *square, const uint32_t *mat) {
    for (uint32_t n = 0u; n < 32u; n++) {
        square[n] = gf2_matrix_times(mat, mat[n]);
    }
}

uint32_t ikb_crc32_combine(uint32_t crc1, uint32_t crc2, uint64_t len2) {
    if (len2 == 0ull) {
        return crc1;
    }
    if (crc1 == 0u) {
        return crc2;
    }

    /* Stack usage: 2 * 32 * 4 = 256 B (< 512 B budget) */
    uint32_t even[32];
    uint32_t odd[32];

    odd[0] = 0xEDB88320u;
    uint32_t row = 1u;
    for (uint32_t n = 1u; n < 32u; n++) {
        odd[n] = row;
        row <<= 1;
    }

    gf2_matrix_square(even, odd); /* 2-bit zero operator */
    gf2_matrix_square(odd, even); /* 4-bit zero operator */

    do {
        gf2_matrix_square(even, odd);
        if ((len2 & 1ull) != 0ull) {
            crc1 = gf2_matrix_times(even, crc1);
        }
        len2 >>= 1;
        if (len2 == 0ull) {
            break;
        }

        gf2_matrix_square(odd, even);
        if ((len2 & 1ull) != 0ull) {
            crc1 = gf2_matrix_times(odd, crc1);
        }
        len2 >>= 1;
    } while (len2 != 0ull);

    return crc1 ^ crc2;
}
