#include "rd_internal.h"

void rd_layout_cfg_default(rd_layout_cfg_t *out_cfg) {
    if (out_cfg == NULL) {
        return;
    }
    memset(out_cfg, 0, sizeof(*out_cfg));
    out_cfg->viewport_w           = 684u;
    out_cfg->viewport_h           = 1216u;
    out_cfg->margin_left          = 36u;
    out_cfg->margin_right         = 36u;
    out_cfg->margin_top           = 40u;
    out_cfg->margin_bottom        = 40u;
    out_cfg->base_size_px         = 28u;
    out_cfg->line_gap             = -1;
    out_cfg->para_gap             = -1;
    out_cfg->indent_em            = 2u;
    out_cfg->letter_gap           = 0;
    out_cfg->cjk_latin_gap        = -1;
    out_cfg->justify              = true;
    out_cfg->hang_punct           = true;
    out_cfg->avoid_lone_last_char = true;
    out_cfg->image_mode           = (uint8_t)RD_IMAGE_ALL;
    out_cfg->max_image_h          = 0u;
    out_cfg->footnote_style       = (uint8_t)RD_FOOTNOTE_CIRCLED;
    out_cfg->h1_align_left        = false;
}

uint16_t rd_style_target_size(uint16_t base_size_px, uint8_t style_flags, uint8_t heading_level) {
    uint32_t sz = (base_size_px > 0u) ? (uint32_t)base_size_px : 16u;
    if ((style_flags & (uint8_t)RD_STYLE_HEADING) != 0u) {
        if (heading_level == 1u) {
            sz = (sz * 150u + 50u) / 100u;
        } else if (heading_level == 2u) {
            sz = (sz * 130u + 50u) / 100u;
        } else if (heading_level == 3u) {
            sz = (sz * 115u + 50u) / 100u;
        }
    }
    if ((style_flags & (uint8_t)(RD_STYLE_SUP | RD_STYLE_SUB)) != 0u) {
        sz = (sz * 70u + 50u) / 100u;
    }
    if (sz == 0u) {
        sz = 1u;
    }
    if (sz > 65535u) {
        sz = 65535u;
    }
    return (uint16_t)sz;
}

size_t rd_utf8_decode_one(const uint8_t *s, size_t len, uint32_t *out_cp) {
    if (s == NULL || out_cp == NULL || len == 0u) {
        return 0u;
    }
    uint8_t b0 = s[0];
    if (b0 < 0x80u) {
        *out_cp = (uint32_t)b0;
        return 1u;
    }
    if (b0 < 0xC2u || b0 > 0xF4u) {
        return 0u;
    }
    if (b0 < 0xE0u) {
        if (len < 2u || (s[1] & 0xC0u) != 0x80u) {
            return 0u;
        }
        *out_cp = (((uint32_t)(b0 & 0x1Fu)) << 6) | (uint32_t)(s[1] & 0x3Fu);
        return 2u;
    }
    if (b0 < 0xF0u) {
        if (len < 3u || (s[1] & 0xC0u) != 0x80u || (s[2] & 0xC0u) != 0x80u) {
            return 0u;
        }
        if (b0 == 0xE0u && s[1] < 0xA0u) {
            return 0u;
        }
        if (b0 == 0xEDu && s[1] >= 0xA0u) {
            return 0u;
        }
        *out_cp = (((uint32_t)(b0 & 0x0Fu)) << 12)
                | (((uint32_t)(s[1] & 0x3Fu)) << 6)
                | (uint32_t)(s[2] & 0x3Fu);
        return 3u;
    }
    if (len < 4u
        || (s[1] & 0xC0u) != 0x80u
        || (s[2] & 0xC0u) != 0x80u
        || (s[3] & 0xC0u) != 0x80u) {
        return 0u;
    }
    if (b0 == 0xF0u && s[1] < 0x90u) {
        return 0u;
    }
    if (b0 == 0xF4u && s[1] >= 0x90u) {
        return 0u;
    }
    *out_cp = (((uint32_t)(b0 & 0x07u)) << 18)
            | (((uint32_t)(s[1] & 0x3Fu)) << 12)
            | (((uint32_t)(s[2] & 0x3Fu)) << 6)
            | (uint32_t)(s[3] & 0x3Fu);
    return 4u;
}

/* design.md §4.5 rule 9: default-ignorable codepoints rendered at zero width:
 *   U+200B..U+200F (includes U+200D ZWJ), U+2060..U+2064, U+FEFF, U+FE00..U+FE0F.
 *   (Unbroken U+00AD soft hyphen is handled as a zero-width break candidate.) */
bool rd_is_default_ignorable(uint32_t cp) {
    return (cp >= 0x200Bu && cp <= 0x200Fu)
        || (cp >= 0x2060u && cp <= 0x2064u)
        || cp == 0xFEFFu
        || (cp >= 0xFE00u && cp <= 0xFE0Fu);
}

uint32_t rd_utf8_count_utf16(const uint8_t *s, size_t len) {
    uint32_t units = 0u;
    size_t pos = 0u;
    while (pos < len) {
        uint32_t cp = 0u;
        size_t adv = rd_utf8_decode_one(s + pos, len - pos, &cp);
        if (adv == 0u) {
            break;
        }
        units += (cp > 0xFFFFu) ? 2u : 1u;
        pos += adv;
    }
    return units;
}

static uint8_t append_u32_decimal(uint32_t val, uint32_t *dst) {
    uint32_t rev[10];
    uint8_t n = 0u;
    if (val == 0u) {
        dst[0] = (uint32_t)'0';
        return 1u;
    }
    while (val > 0u && n < 10u) {
        rev[n++] = (uint32_t)'0' + (val % 10u);
        val /= 10u;
    }
    for (uint8_t i = 0u; i < n; i++) {
        dst[i] = rev[n - 1u - i];
    }
    return n;
}

uint8_t rd_format_footnote_marker(uint16_t footnote_index, uint8_t footnote_style,
                                  uint32_t out_cps[10]) {
    if (out_cps == NULL || footnote_style >= (uint8_t)RD_FOOTNOTE_HIDDEN) {
        return 0u;
    }
    uint32_t num = (uint32_t)footnote_index + 1u;
    if (footnote_style == (uint8_t)RD_FOOTNOTE_CIRCLED) {
        if (num >= 1u && num <= 20u) {
            out_cps[0] = 0x2460u + (num - 1u);
            return 1u;
        }
        uint8_t k = 0u;
        out_cps[k++] = (uint32_t)'(';
        k = (uint8_t)(k + append_u32_decimal(num, out_cps + k));
        out_cps[k++] = (uint32_t)')';
        return k;
    }

    /* RD_FOOTNOTE_BRACKET: [注N] */
    uint8_t k = 0u;
    out_cps[k++] = (uint32_t)'[';
    out_cps[k++] = 0x6CE8u; /* 注 */
    k = (uint8_t)(k + append_u32_decimal(num, out_cps + k));
    out_cps[k++] = (uint32_t)']';
    return k;
}
