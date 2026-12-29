#include "rd_internal.h"

/* -------------------------------------------------------------------------
 * CJK Kinsoku tables (design.md §8.3(3))
 * ------------------------------------------------------------------------- */
bool rd_is_kinsoku_no_start_raw(uint32_t cp) {
    switch (cp) {
        /* Halfwidth prohibit-line-start */
        case 0x0021u: /* ! */
        case 0x0022u: /* " */
        case 0x0025u: /* % */
        case 0x0027u: /* ' */
        case 0x0029u: /* ) */
        case 0x002Cu: /* , */
        case 0x002Eu: /* . */
        case 0x003Au: /* : */
        case 0x003Bu: /* ; */
        case 0x003Fu: /* ? */
        case 0x005Du: /* ] */
        case 0x007Du: /* } */
        /* Fullwidth & CJK prohibit-line-start */
        case 0x00B7u: /* · */
        case 0x2014u: /* — */
        case 0x2019u: /* ’ */
        case 0x201Du: /* ” */
        case 0x2025u: /* ‥ */
        case 0x2026u: /* … */
        case 0x2030u: /* ‰ */
        case 0x2103u: /* ℃ */
        case 0x22EFu: /* ⋯ */
        case 0x3001u: /* 、 */
        case 0x3002u: /* 。 */
        case 0x3009u: /* 〉 */
        case 0x300Bu: /* 》 */
        case 0x300Du: /* 」 */
        case 0x300Fu: /* 』 */
        case 0x3011u: /* 】 */
        case 0x3015u: /* 〕 */
        case 0x3017u: /* 〗 */
        case 0x3019u: /* 〙 */
        case 0x301Bu: /* 〛 */
        case 0x30FBu: /* ・ */
        case 0xFF01u: /* ！ */
        case 0xFF05u: /* ％ */
        case 0xFF09u: /* ） */
        case 0xFF0Cu: /* ， */
        case 0xFF0Eu: /* ． */
        case 0xFF1Au: /* ： */
        case 0xFF1Bu: /* ； */
        case 0xFF1Fu: /* ？ */
        case 0xFF3Du: /* ］ */
        case 0xFF5Du: /* ｝ */
        case 0xFF5Eu: /* ～ */
            return true;
        default:
            return false;
    }
}

bool rd_is_kinsoku_no_end_raw(uint32_t cp) {
    switch (cp) {
        /* Halfwidth prohibit-line-end */
        case 0x0023u: /* # */
        case 0x0024u: /* $ */
        case 0x0028u: /* ( */
        case 0x005Bu: /* [ */
        case 0x007Bu: /* { */
        case 0x00A3u: /* £ */
        case 0x00A5u: /* ¥ */
        /* Fullwidth & CJK prohibit-line-end */
        case 0x2018u: /* ‘ */
        case 0x201Cu: /* “ */
        case 0x3008u: /* 〈 */
        case 0x300Au: /* 《 */
        case 0x300Cu: /* 「 */
        case 0x300Eu: /* 『 */
        case 0x3010u: /* 【 */
        case 0x3014u: /* 〔 */
        case 0x3016u: /* 〖 */
        case 0x3018u: /* 〘 */
        case 0x301Au: /* 〚 */
        case 0xFF03u: /* ＃ */
        case 0xFF04u: /* ＄ */
        case 0xFF08u: /* （ */
        case 0xFF3Bu: /* ［ */
        case 0xFF5Bu: /* ｛ */
        case 0xFFE5u: /* ￥ */
            return true;
        default:
            return false;
    }
}

bool rd_is_ascii_quote(uint32_t cp) {
    return cp == 0x0022u || cp == 0x0027u;
}

bool rd_ascii_quote_is_opening(uint32_t prev_cp, bool has_prev) {
    if (!has_prev) {
        return true;
    }
    if (prev_cp == 0x0020u || prev_cp == 0x3000u || prev_cp == 0x0009u) {
        return true;
    }
    return rd_is_kinsoku_no_end_raw(prev_cp);
}

bool rd_is_kinsoku_no_start_ctx(uint32_t cp, uint32_t prev_cp, bool has_prev) {
    if (rd_is_ascii_quote(cp)) {
        return !rd_ascii_quote_is_opening(prev_cp, has_prev);
    }
    return rd_is_kinsoku_no_start_raw(cp);
}

bool rd_is_kinsoku_no_end_ctx(uint32_t cp, uint32_t prev_cp, bool has_prev) {
    if (rd_is_ascii_quote(cp)) {
        return rd_ascii_quote_is_opening(prev_cp, has_prev);
    }
    return rd_is_kinsoku_no_end_raw(cp);
}

bool rd_is_indivisible_pair(uint32_t cp1, uint32_t cp2) {
    if (cp1 != cp2) {
        return false;
    }
    return cp1 == 0x2014u /* —— */
        || cp1 == 0x2026u /* …… */
        || cp1 == 0x22EFu;/* ⋯⋯ */
}

bool rd_is_cjk_char(uint32_t cp) {
    if (cp >= 0x4E00u && cp <= 0x9FFFu) {
        return true; /* CJK Unified Ideographs */
    }
    if (cp >= 0x3400u && cp <= 0x4DBFu) {
        return true; /* CJK Extension A */
    }
    if (cp >= 0x3040u && cp <= 0x309Fu) {
        return true; /* Hiragana */
    }
    if (cp >= 0x30A0u && cp <= 0x30FFu && cp != 0x30FBu) {
        return true; /* Katakana (excluding middle dot) */
    }
    if (cp >= 0xAC00u && cp <= 0xD7AFu) {
        return true; /* Hangul Syllables */
    }
    if (cp >= 0xF900u && cp <= 0xFAFFu) {
        return true; /* CJK Compatibility Ideographs */
    }
    if (cp >= 0x20000u && cp <= 0x2FA1Fu) {
        return true; /* CJK Extensions B..F & Supplement */
    }
    return false;
}

bool rd_is_fullwidth_punct(uint32_t cp) {
    if (cp >= 0x3000u && cp <= 0x303Fu) {
        return true;
    }
    if (cp >= 0xFE30u && cp <= 0xFE6Fu) {
        return true;
    }
    if (cp >= 0xFF01u && cp <= 0xFF60u) {
        return true;
    }
    return cp == 0x2014u
        || cp == 0x2018u
        || cp == 0x2019u
        || cp == 0x201Cu
        || cp == 0x201Du
        || cp == 0x2025u
        || cp == 0x2026u
        || cp == 0x22EFu;
}

/* -------------------------------------------------------------------------
 * UAX #14 minimal Western word classification (design.md §8.3(3))
 * ------------------------------------------------------------------------- */
bool rd_is_word_letter(uint32_t cp) {
    if ((cp >= 0x0041u && cp <= 0x005Au) || (cp >= 0x0061u && cp <= 0x007Au)) {
        return true;
    }
    if (cp >= 0x00C0u && cp <= 0x024Fu && cp != 0x00D7u && cp != 0x00F7u) {
        return true;
    }
    if (cp >= 0x1E00u && cp <= 0x1EFFu) {
        return true;
    }
    if (cp >= 0x0370u && cp <= 0x03FFu) {
        return true;
    }
    if (cp >= 0x0400u && cp <= 0x04FFu) {
        return true;
    }
    return false;
}

bool rd_is_ascii_digit(uint32_t cp) {
    return cp >= 0x0030u && cp <= 0x0039u;
}

bool rd_is_combining_mark(uint32_t cp) {
    return cp >= 0x0300u && cp <= 0x036Fu;
}

bool rd_is_word_char_ctx(uint32_t cp, uint32_t prev_cp, bool has_prev,
                         uint32_t next_cp, bool has_next) {
    if (rd_is_word_letter(cp) || rd_is_ascii_digit(cp) || rd_is_combining_mark(cp)) {
        return true;
    }
    /* Internal apostrophe (' or ’) between two word letters */
    if ((cp == 0x0027u || cp == 0x2019u) && has_prev && has_next) {
        if (rd_is_word_letter(prev_cp) && rd_is_word_letter(next_cp)) {
            return true;
        }
    }
    /* Internal numeric decimal/thousands separator (. or ,) between two digits */
    if ((cp == 0x002Eu || cp == 0x002Cu) && has_prev && has_next) {
        if (rd_is_ascii_digit(prev_cp) && rd_is_ascii_digit(next_cp)) {
            return true;
        }
    }
    return false;
}

bool rd_is_hyphen_break_ctx(uint32_t cp, uint32_t prev_cp, bool has_prev,
                            uint32_t next_cp, bool has_next) {
    if (cp != 0x002Du && cp != 0x2010u) {
        return false;
    }
    return has_prev && has_next && rd_is_word_letter(prev_cp) && rd_is_word_letter(next_cp);
}
