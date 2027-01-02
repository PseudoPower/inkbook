/* Makes an .ikd dictionary (docs/companion-formats.md, section 9) of the CSV of
 * ECDICT, https://github.com/skywind3000/ECDICT:
 *
 *   ecdict2ikd ecdict.csv en-zh.ikd [--top 50000] [--version TEXT]
 *
 * Columns are found by their names in the first line. The same input gives the
 * same file. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ikb/ikb_codec.h"

#define WORD_MAX_LEN 255u
#define BLOCK_RAW    32768u
#define GLOSS_CHARS  7u
#define HEAD_SIZE    96u
#define NONE         UINT32_MAX

static const char license_text[] =
    "ECDICT, https://github.com/skywind3000/ECDICT\n"
    "MIT License. Copyright (c) 2025 Linwei\n"
    "Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated "
    "documentation files (the \"Software\"), to deal in the Software without restriction, including without limitation "
    "the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and "
    "to permit persons to whom the Software is furnished to do so, subject to the following conditions:\n"
    "The above copyright notice and this permission notice shall be included in all copies or substantial portions of "
    "the Software.\n"
    "THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED "
    "TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE "
    "AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF "
    "CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS "
    "IN THE SOFTWARE.";

/* ---- Memory ---- */

static void die(const char *what)
{
    fprintf(stderr, "ecdict2ikd: %s\n", what);
    exit(1);
}

static void *grow(void *p, size_t n)
{
    p = realloc(p, n != 0u ? n : 1u);
    if (p == NULL) die("out of memory");
    return p;
}

typedef struct {
    uint8_t *data;
    size_t   len, cap;
} buf_t;

static void put(buf_t *b, const void *data, size_t n)
{
    if (b->cap - b->len < n) {
        b->cap = (b->len + n) * 2u;
        b->data = grow(b->data, b->cap);
    }
    if (n != 0u) memcpy(b->data + b->len, data, n);
    b->len += n;
}

static void set_le(uint8_t *to, uint64_t v, uint32_t bytes)
{
    for (uint32_t i = 0u; i < bytes; ++i) to[i] = (uint8_t)(v >> (8u * i));
}

static void put_le(buf_t *b, uint64_t v, uint32_t bytes)
{
    uint8_t raw[8];
    set_le(raw, v, bytes);
    put(b, raw, bytes);
}

/* ---- The CSV ---- */

enum { C_WORD, C_PHONETIC, C_DEFINITION, C_TRANSLATION, C_POS, C_BNC, C_FRQ, C_EXCHANGE, COLUMNS };
static const char *const names[COLUMNS] = {"word", "phonetic", "definition", "translation", "pos", "bnc", "frq", "exchange"};

typedef struct {
    char    *field[COLUMNS]; /* in the text of the file */
    char    *word; /* as it is looked up */
    uint32_t rank; /* NONE = not known */
    uint32_t order;
} row_t;

typedef struct {
    row_t *row;
    size_t count, cap;
} rows_t;

/* One field, unquoted in its place. Returns what follows. */
static char *next_field(char *p, char **field, bool *last)
{
    char *to = p;
    *field = p;
    if (*p == '"') {
        for (++p; *p != '\0'; ++p) {
            if (*p == '"') {
                if (p[1] != '"') break;
                ++p;
            }
            *to++ = *p;
        }
        if (*p == '"') ++p;
    }
    while (*p != ',' && *p != '\n' && *p != '\0') *to++ = *p++;
    *last = *p != ',';
    if (*p != '\0') ++p;
    if (to > *field && to[-1] == '\r') --to;
    *to = '\0';
    return p;
}

/* Section 9.1. */
static bool normalize(const char *s, char out[WORD_MAX_LEN + 1u])
{
    size_t n = 0u, len = strlen(s);
    while (len != 0u && (uint8_t)s[len - 1u] <= ' ') --len;
    size_t i = 0u;
    while (i < len && (uint8_t)s[i] <= ' ') ++i;
    while (i < len) {
        if (n == WORD_MAX_LEN) return false;
        if (len - i >= 3u && memcmp(s + i, "\xE2\x80\x99", 3u) == 0) {
            out[n++] = '\'';
            i += 3u;
            continue;
        }
        out[n++] = (char)(s[i] >= 'A' && s[i] <= 'Z' ? s[i] + 32 : s[i]);
        ++i;
    }
    out[n] = '\0';
    return n != 0u;
}

static uint32_t rank_of(const row_t *r)
{
    const unsigned long a = strtoul(r->field[C_BNC], NULL, 10), b = strtoul(r->field[C_FRQ], NULL, 10);
    const unsigned long best = a == 0u ? b : b == 0u ? a : a < b ? a : b;
    return best == 0u || best >= NONE ? NONE : (uint32_t)best;
}

/* "\n" is written out in ECDICT. */
static void unescape(char *s)
{
    char *to = s;
    for (; *s != '\0'; ++s) {
        if (s[0] == '\\' && (s[1] == 'n' || s[1] == 'r')) {
            if (*++s == 'n') *to++ = '\n';
        } else if (*s != '\r') {
            *to++ = *s;
        }
    }
    while (to[0] != '\0') *to = '\0';
}

static void read_rows(char *p, rows_t *out)
{
    static char empty[1];
    int at[64];
    bool last = false;
    uint32_t columns = 0u, found = 0u;
    if (memcmp(p, "\xEF\xBB\xBF", 3u) == 0) p += 3;
    while (!last) {
        char *name;
        p = next_field(p, &name, &last);
        if (columns == 64u) die("too many columns");
        at[columns] = -1;
        for (int i = 0; i < COLUMNS; ++i) {
            if (strcmp(name, names[i]) != 0) continue;
            at[columns] = i;
            ++found;
        }
        ++columns;
    }
    if (found != COLUMNS) die("not the CSV of ECDICT: a column is missing");
    while (*p != '\0') {
        if (out->count == out->cap) {
            out->cap = out->cap * 2u + 1024u;
            out->row = grow(out->row, out->cap * sizeof(row_t));
        }
        row_t *r = &out->row[out->count];
        for (int i = 0; i < COLUMNS; ++i) r->field[i] = empty;
        last = false;
        for (uint32_t c = 0u; !last; ++c) {
            char *field;
            p = next_field(p, &field, &last);
            if (c < columns && at[c] >= 0) r->field[at[c]] = field;
        }
        char word[WORD_MAX_LEN + 1u];
        if (!normalize(r->field[C_WORD], word)) continue;
        r->word = memcpy(grow(NULL, strlen(word) + 1u), word, strlen(word) + 1u);
        unescape(r->field[C_DEFINITION]);
        unescape(r->field[C_TRANSLATION]);
        r->rank = rank_of(r);
        r->order = (uint32_t)out->count++;
    }
}

static int by_word(const void *a, const void *b)
{
    const row_t *x = a, *y = b;
    const int c = strcmp(x->word, y->word); /* as unsigned bytes */
    return c != 0 ? c : x->order < y->order ? -1 : x->order > y->order;
}

/* ---- Short glosses ---- */

/* Length of the character at s, and whether it is a Han one. */
static uint32_t char_at(const char *s, bool *han)
{
    const uint8_t c = (uint8_t)s[0];
    const uint32_t n = c < 0x80u ? 1u : c < 0xE0u ? 2u : c < 0xF0u ? 3u : 4u;
    for (uint32_t i = 1u; i < n; ++i) {
        if (s[i] == '\0') return i;
    }
    *han = n == 3u && c >= 0xE4u && c <= 0xE9u;
    return n;
}

static bool starts(const char *s, const char *with) { return strncmp(s, with, strlen(with)) == 0; }

static bool is_break(const char *s)
{
    static const char *const marks[] = {",", ";", "，", "；", "、", "/", "。", "\n", "|", ":"};
    for (size_t i = 0u; i < sizeof(marks) / sizeof(marks[0]); ++i) {
        if (starts(s, marks[i])) return true;
    }
    return *s == '\0';
}

/* Skips "(...)", "[...]" and their wide and Chinese kin. */
static const char *skip_aside(const char *s)
{
    static const char *const pair[][2] = {{"(", ")"}, {"[", "]"}, {"（", "）"}, {"【", "】"}, {"<", ">"}, {"{", "}"}};
    for (size_t i = 0u; i < sizeof(pair) / sizeof(pair[0]); ++i) {
        if (!starts(s, pair[i][0])) continue;
        const char *line = strchr(s, '\n'), *end = strstr(s, pair[i][1]);
        if (end != NULL && (line == NULL || end < line)) return end + strlen(pair[i][1]);
        return s + strlen(pair[i][0]);
    }
    return s;
}

/* The first meaning on this line that is short and Chinese. */
static bool gloss_of_line(const char *s, char *out, size_t *out_len)
{
    while (*s != '\0' && *s != '\n') {
        char text[64];
        size_t n = 0u;
        uint32_t chars = 0u;
        bool fits = true, any = false;
        while (!is_break(s)) {
            const char *behind = skip_aside(s);
            if (behind != s) {
                s = behind;
                continue;
            }
            bool han = false;
            const uint32_t len = char_at(s, &han);
            if (*s != ' ') {
                if (!han && starts(s, "…") == false && starts(s, "的") == false) fits = false;
                if (n + len > sizeof(text)) fits = false;
                if (fits) {
                    memcpy(text + n, s, len);
                    n += len;
                    ++chars;
                    any = any || han;
                }
            }
            s += len;
        }
        if (fits && any && chars <= GLOSS_CHARS) {
            memcpy(out, text, n);
            *out_len = n;
            return true;
        }
        if (*s != '\0' && *s != '\n') {
            bool han;
            s += char_at(s, &han);
        }
    }
    return false;
}

/* Behind "vt. ", and which one it is: its first letter, 0 = none. */
static const char *behind_class(const char *line, char *class)
{
    const char *p = line;
    while (*p >= 'a' && *p <= 'z') ++p;
    *class = '\0';
    if (p == line || p - line > 6 || *p != '.') return line;
    *class = line[0];
    if (starts(line, "ad")) *class = 'r'; /* as the column pos has it */
    else if (starts(line, "a")) *class = 'j';
    ++p;
    while (*p == ' ') ++p;
    return p;
}

/* "v:12/n:88": the share of the class. */
static unsigned long share_of(const char *pos, char class)
{
    for (const char *p = pos; class != '\0' && p != NULL && *p != '\0';) {
        if (p[0] == class && p[1] == ':') return strtoul(p + 2, NULL, 10) + 1u;
        p = strchr(p, '/');
        if (p != NULL) ++p;
    }
    return 0u;
}

static size_t short_gloss(const row_t *r, char out[64])
{
    unsigned long best = 0u;
    size_t len = 0u;
    for (const char *line = r->field[C_TRANSLATION]; line != NULL;) {
        char class, text[64];
        size_t n = 0u;
        const char *s = behind_class(line, &class);
        const unsigned long share = share_of(r->field[C_POS], class) * 2u + (class != '\0' ? 2u : 1u);
        /* A line in brackets is of some trade: only if there is nothing else. */
        const unsigned long worth = *line == '[' ? 1u : share + 1u;
        if (worth > best && gloss_of_line(s, text, &n)) {
            best = worth;
            len = n;
            memcpy(out, text, n);
        }
        line = strchr(line, '\n');
        if (line != NULL) ++line;
    }
    return len;
}

static bool capital(const row_t *r)
{
    const char c = r->field[C_WORD][0];
    return c >= 'A' && c <= 'Z';
}

/* ---- Sections ---- */

typedef struct {
    const row_t *row;  /* the one that counts */
    bool         name; /* written with a capital in every entry */
} common_t;

typedef struct {
    char     word[WORD_MAX_LEN + 1u];
    uint32_t common, rank;
} form_t;

static void string_entry(buf_t *pool, size_t entries, size_t entry, uint8_t *to, const char *s, size_t n)
{
    set_le(to, entries * entry + pool->len, 4u);
    put(pool, s, n);
}

static buf_t make_common(const common_t *c, size_t count)
{
    buf_t out = {0}, pool = {0};
    for (size_t i = 0u; i < count; ++i) {
        uint8_t e[12] = {0};
        char gloss[64];
        const size_t n = short_gloss(c[i].row, gloss), len = strlen(c[i].row->word);
        string_entry(&pool, count, sizeof(e), e, c[i].row->word, len);
        put(&pool, gloss, n);
        set_le(e + 4, c[i].row->rank, 4u);
        e[8] = (uint8_t)len;
        e[9] = c[i].name ? 1u : 0u;
        set_le(e + 10, n, 2u);
        put(&out, e, sizeof(e));
    }
    put(&out, pool.data, pool.len);
    free(pool.data);
    return out;
}

static int by_form(const void *a, const void *b)
{
    const form_t *x = a, *y = b;
    const int c = strcmp(x->word, y->word);
    if (c != 0) return c;
    return x->rank != y->rank ? (x->rank < y->rank ? -1 : 1) : x->common < y->common ? -1 : x->common > y->common;
}

static buf_t make_forms(const common_t *c, size_t count, uint32_t *out_count)
{
    form_t *f = NULL;
    size_t n = 0u, cap = 0u;
    for (size_t i = 0u; i < count; ++i) {
        if (c[i].name) continue;
        for (const char *p = c[i].row->field[C_EXCHANGE]; *p != '\0';) {
            const size_t len = strcspn(p, "/");
            if (len > 2u && p[1] == ':' && strchr("pdi3rts", p[0]) != NULL && len - 2u <= WORD_MAX_LEN) {
                char raw[WORD_MAX_LEN + 1u];
                if (n == cap) {
                    cap = cap * 2u + 1024u;
                    f = grow(f, cap * sizeof(f[0]));
                }
                memcpy(raw, p + 2, len - 2u);
                raw[len - 2u] = '\0';
                f[n].common = (uint32_t)i;
                f[n].rank = c[i].row->rank;
                if (normalize(raw, f[n].word) && strcmp(f[n].word, c[i].row->word) != 0) ++n;
            }
            p += len;
            if (*p == '/') ++p;
        }
    }
    if (n != 0u) qsort(f, n, sizeof(f[0]), by_form);
    size_t kept = 0u;
    for (size_t i = 0u; i < n; ++i) {
        if (kept == 0u || strcmp(f[kept - 1u].word, f[i].word) != 0) f[kept++] = f[i];
    }
    buf_t out = {0}, pool = {0};
    for (size_t i = 0u; i < kept; ++i) {
        uint8_t e[12] = {0};
        const size_t len = strlen(f[i].word);
        string_entry(&pool, kept, sizeof(e), e, f[i].word, len);
        set_le(e + 4, f[i].common, 4u);
        e[8] = (uint8_t)len;
        put(&out, e, sizeof(e));
    }
    put(&out, pool.data, pool.len);
    free(pool.data);
    free(f);
    *out_count = (uint32_t)kept;
    return out;
}

static void put_text(buf_t *b, uint32_t tag, const char *s, size_t n)
{
    if (n == 0u) return;
    while (n > 65535u || (n == 65535u && ((uint8_t)s[n] & 0xC0u) == 0x80u)) --n; /* whole characters, near enough */
    while (n != 0u && s[n] != '\0' && ((uint8_t)s[n] & 0xC0u) == 0x80u) --n;
    put_le(b, tag, 2u);
    put_le(b, n, 2u);
    put(b, s, n);
}

/* ECDICT writes some sounds with Cyrillic letters, others with signs that fonts
 * for Chinese lack. In place: nothing gets longer. */
static void plain_sounds(char *s)
{
    static const struct { const char *from, *to; } c[] = {
        {"ә", "ə"}, {"є", "ɛ"}, {"ɒ", "ɔ"}, {"ɪ", "i"}, {"ʊ", "u"}, {"ˈ", "'"}, {"ˌ", ","}, {"ː", ":"}
    };
    char *to = s;
    while (*s != '\0') {
        size_t i = 0u;
        while (i < sizeof(c) / sizeof(c[0]) && strncmp(s, c[i].from, strlen(c[i].from)) != 0) ++i;
        if (i == sizeof(c) / sizeof(c[0])) {
            *to++ = *s++;
            continue;
        }
        s += strlen(c[i].from);
        memcpy(to, c[i].to, strlen(c[i].to));
        to += strlen(c[i].to);
    }
    *to = '\0';
}

static void put_entry(buf_t *b, const row_t *r)
{
    buf_t e = {0};
    const char *word = r->field[C_WORD];
    plain_sounds(r->field[C_PHONETIC]);
    put_text(&e, 1u, r->word, strlen(r->word));
    if (strcmp(word, r->word) != 0) put_text(&e, 2u, word, strlen(word));
    for (uint32_t i = 0u; i < 3u; ++i) {
        static const int column[3] = {C_PHONETIC, C_TRANSLATION, C_DEFINITION};
        put_text(&e, 3u + i, r->field[column[i]], strlen(r->field[column[i]]));
    }
    put_le(b, e.len, 4u);
    put(b, e.data, e.len);
    free(e.data);
}

static void end_block(buf_t *raw, const row_t *first, buf_t *index, buf_t *pool, buf_t *blocks, uint32_t *count)
{
    static uint8_t scratch[IKB_LZ4_SCRATCH_SIZE];
    if (raw->len == 0u) return;
    uint8_t *packed = grow(NULL, raw->len), e[24] = {0};
    size_t n = 0u;
    const bool lz4 = ikb_lz4_encode_with_scratch(raw->data, raw->len, packed, raw->len, scratch, &n) == IKB_OK;
    const uint8_t *data = lz4 ? packed : raw->data;
    if (!lz4) n = raw->len;
    set_le(e, pool->len, 4u); /* the entries go before it, when their number is known */
    set_le(e + 4, strlen(first->word), 2u);
    e[6] = lz4 ? (uint8_t)IKB_CODEC_LZ4_RAW : (uint8_t)IKB_CODEC_RAW;
    set_le(e + 8, blocks->len, 4u);
    set_le(e + 12, n, 4u);
    set_le(e + 16, raw->len, 4u);
    set_le(e + 20, ikb_crc32(data, n), 4u);
    put(index, e, sizeof(e));
    put(pool, first->word, strlen(first->word));
    put(blocks, data, n);
    free(packed);
    raw->len = 0u;
    ++*count;
}

static buf_t make_blocks(const rows_t *rows, buf_t *blocks, uint32_t *count)
{
    buf_t index = {0}, pool = {0}, raw = {0}, same = {0};
    const row_t *first = NULL;
    for (size_t i = 0u; i < rows->count;) {
        const row_t *r = &rows->row[i];
        same.len = 0u;
        for (; i < rows->count && strcmp(rows->row[i].word, r->word) == 0; ++i) put_entry(&same, &rows->row[i]);
        if (raw.len != 0u && raw.len + same.len > BLOCK_RAW) end_block(&raw, first, &index, &pool, blocks, count);
        if (raw.len == 0u) first = r;
        put(&raw, same.data, same.len);
        if (raw.len > 262144u) die("one word has too much said about it");
    }
    end_block(&raw, first, &index, &pool, blocks, count);
    for (uint32_t i = 0u; i < *count; ++i) {
        uint8_t *e = index.data + i * 24u;
        const uint32_t at = e[0] | (uint32_t)e[1] << 8 | (uint32_t)e[2] << 16 | (uint32_t)e[3] << 24;
        set_le(e, (uint64_t)at + *count * 24u, 4u);
    }
    put(&index, pool.data, pool.len);
    free(pool.data);
    free(raw.data);
    free(same.data);
    return index;
}

/* ---- */

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t len = 0u, cap = 1u << 20;
    char *data = grow(NULL, cap + 3u);
    if (f == NULL) die("cannot read the CSV");
    for (size_t n; (n = fread(data + len, 1u, cap - len, f)) != 0u;) {
        len += n;
        if (len == cap) data = grow(data, (cap *= 2u) + 3u);
    }
    if (ferror(f) != 0) die("cannot read the CSV");
    fclose(f);
    memset(data + len, 0, 3u);
    return data;
}

int main(int argc, char **argv)
{
    unsigned long top = 50000u;
    const char *version = "";
    for (int i = 3; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "--top") == 0) top = strtoul(argv[i + 1], NULL, 10);
        else if (strcmp(argv[i], "--version") == 0) version = argv[i + 1];
        else argc = 0;
    }
    if (argc < 3 || argc % 2 == 0) {
        fprintf(stderr, "ecdict2ikd ecdict.csv OUT.ikd [--top 50000] [--version TEXT]\n");
        return 2;
    }
    char *text = read_file(argv[1]);
    rows_t rows = {0};
    read_rows(text, &rows);
    if (rows.count == 0u) die("no words in it");
    qsort(rows.row, rows.count, sizeof(row_t), by_word);

    common_t *common = grow(NULL, rows.count * sizeof(common_t));
    size_t commons = 0u;
    for (size_t i = 0u; i < rows.count;) {
        common_t c = {.row = &rows.row[i], .name = true};
        const size_t start = i;
        for (; i < rows.count && strcmp(rows.row[i].word, rows.row[start].word) == 0; ++i) {
            const row_t *r = &rows.row[i];
            c.name = c.name && capital(r);
            /* What is written small says more about the word; then the more common one. */
            const bool better = capital(r) != capital(c.row) ? capital(c.row) : r->rank < c.row->rank;
            if (better) c.row = r;
        }
        if (c.row->rank <= top && strchr(c.row->word, ' ') == NULL) common[commons++] = c;
    }

    uint32_t forms = 0u, blocks = 0u;
    buf_t part[5] = {{0}};
    put_text(&part[0], 1u, "ECDICT", 6u);
    put_text(&part[0], 2u, "en", 2u);
    put_text(&part[0], 3u, "zh-Hans", 7u);
    put_text(&part[0], 4u, version, strlen(version));
    put_text(&part[0], 5u, license_text, sizeof(license_text) - 1u);
    part[1] = make_common(common, commons);
    part[2] = make_forms(common, commons, &forms);
    part[3] = make_blocks(&rows, &part[4], &blocks);

    uint8_t head[HEAD_SIZE] = {'I', 'K', 'D', '1', 1};
    uint64_t at = HEAD_SIZE;
    for (uint32_t i = 0u; i < 5u; ++i) {
        at = (at + 3u) & ~(uint64_t)3u;
        set_le(head + 0x1C + i * 12u, at, 4u);
        set_le(head + 0x20 + i * 12u, part[i].len, 4u);
        set_le(head + 0x24 + i * 12u, i == 4u ? 0u : ikb_crc32(part[i].data, part[i].len), 4u);
        at += part[i].len;
    }
    if (at > UINT32_MAX) die("too large");
    set_le(head + 0x08, at, 4u);
    set_le(head + 0x0C, rows.count, 4u);
    set_le(head + 0x10, commons, 4u);
    set_le(head + 0x14, forms, 4u);
    set_le(head + 0x18, blocks, 4u);
    set_le(head + 0x5C, ikb_crc32(head, 0x5Cu), 4u);

    FILE *f = fopen(argv[2], "wb");
    bool ok = f != NULL && fwrite(head, 1u, sizeof(head), f) == sizeof(head);
    size_t done = HEAD_SIZE;
    for (uint32_t i = 0u; i < 5u && ok; ++i) {
        static const uint8_t zero[3];
        const size_t pad = (0u - done) & 3u;
        ok = fwrite(zero, 1u, pad, f) == pad && fwrite(part[i].data, 1u, part[i].len, f) == part[i].len;
        done += pad + part[i].len;
    }
    if (f == NULL || fclose(f) != 0 || !ok) die("cannot write the dictionary");
    printf("%zu entries, %zu common, %u forms, %u blocks, %zu bytes; %zu bytes stay in memory\n", rows.count, commons,
           (unsigned)forms, (unsigned)blocks, done, part[1].len + part[2].len + part[3].len);
    for (uint32_t i = 0u; i < 5u; ++i) free(part[i].data);
    for (size_t i = 0u; i < rows.count; ++i) free(rows.row[i].word);
    free(common);
    free(rows.row);
    free(text);
    return 0;
}
