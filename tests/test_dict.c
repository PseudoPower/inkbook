/* Reads what ecdict2ikd made of testdata/ecdict.csv the way a reader does. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ikb/ikb_codec.h"

static uint8_t *file;
static size_t   size;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static uint32_t u32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t u16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static const uint8_t *part(uint32_t i) { return file + u32(file + 0x1C + i * 12u); }

static bool is(const uint8_t *p, size_t n, const char *s) { return n == strlen(s) && memcmp(p, s, n) == 0; }

/* Entry of COMMON, or NULL. */
static const uint8_t *common(const char *word)
{
    for (uint32_t i = 0u; i < u32(file + 0x10); ++i) {
        const uint8_t *e = part(1) + i * 12u;
        if (is(part(1) + u32(e), e[8], word)) return e;
    }
    return NULL;
}

static void gloss(const char *word, uint32_t rank, const char *text)
{
    const uint8_t *e = common(word);
    CHECK(e != NULL && u32(e + 4) == rank && e[9] == 0u);
    if (!is(part(1) + u32(e) + e[8], u16(e + 10), text)) {
        fprintf(stderr, "%s: %.*s\n", word, (int)u16(e + 10), (const char *)part(1) + u32(e) + e[8]);
        CHECK(false);
    }
}

static const uint8_t *base(const char *form)
{
    for (uint32_t i = 0u; i < u32(file + 0x14); ++i) {
        const uint8_t *e = part(2) + i * 12u;
        if (is(part(2) + u32(e), e[8], form)) return part(1) + u32(e + 4) * 12u;
    }
    return NULL;
}

static void sorted(uint32_t section, uint32_t count)
{
    for (uint32_t i = 1u; i < count; ++i) {
        const uint8_t *a = part(section) + (i - 1u) * 12u, *b = a + 12u;
        const size_t n = a[8] < b[8] ? a[8] : b[8];
        const int c = memcmp(part(section) + u32(a), part(section) + u32(b), n);
        CHECK(c < 0 || (c == 0 && a[8] < b[8]));
    }
}

int main(int argc, char **argv)
{
    FILE *f = argc == 2 ? fopen(argv[1], "rb") : NULL;
    CHECK(f != NULL && fseek(f, 0, SEEK_END) == 0);
    size = (size_t)ftell(f);
    rewind(f);
    file = malloc(size);
    CHECK(file != NULL && fread(file, 1u, size, f) == size);
    fclose(f);

    CHECK(size > 96u && memcmp(file, "IKD1\1\0\0\0", 8u) == 0 && u32(file + 8) == size);
    CHECK(u32(file + 0x5C) == ikb_crc32(file, 0x5Cu) && u32(file + 0x1C) == 0x60u);
    uint32_t end = 0x60u;
    for (uint32_t i = 0u; i < 5u; ++i) {
        const uint8_t *s = file + 0x1C + i * 12u;
        CHECK(u32(s) == ((end + 3u) & ~3u));
        end = u32(s) + u32(s + 4);
        CHECK(end <= size && (i == 4u || u32(s + 8) == ikb_crc32(file + u32(s), u32(s + 4))));
    }
    CHECK(end == size);
    sorted(1u, u32(file + 0x10));
    sorted(2u, u32(file + 0x14));

    gloss("lantern", 7801u, "灯笼");
    gloss("pause", 2011u, "停顿"); /* mostly a verb */
    gloss("ledger", 8406u, "分户总帐");
    gloss("peculiar", 3601u, "特殊的");
    gloss("astonish", 6012u, "使惊讶");
    gloss("march", 1801u, "进军"); /* not the month, which has the better rank */
    gloss("rarity", 8900u, "珍品"); /* not the first, which is long, nor that of a trade */
    gloss("don't", 40u, "");
    CHECK(common("margaret") != NULL && common("margaret")[9] == 1u);
    CHECK(common("zyzzyva") == NULL && common("pause button") == NULL);
    CHECK(base("astonished") == common("astonish") && base("pausing") == common("pause"));
    CHECK(base("saw") == common("see") && base("lantern") == NULL);

    CHECK(u32(file + 0x18) == 1u);
    const uint8_t *b = part(3);
    CHECK(is(part(3) + u32(b), u16(b + 4), "astonish") && u32(b + 20) == ikb_crc32(part(4) + u32(b + 8), u32(b + 12)));
    uint8_t *raw = malloc(u32(b + 16));
    CHECK(raw != NULL);
    if (b[6] == 0u) memcpy(raw, part(4), u32(b + 16));
    else CHECK(b[6] == 2u && ikb_lz4_decode(part(4) + u32(b + 8), u32(b + 12), raw, u32(b + 16)) == IKB_OK);
    uint32_t entries = 0u, marches = 0u;
    for (uint32_t at = 0u; at < u32(b + 16); ++entries) {
        const uint32_t stop = at + 4u + u32(raw + at);
        bool march = false;
        CHECK(stop <= u32(b + 16));
        for (at += 4u; at < stop; at += 4u + u16(raw + at + 2u)) {
            const uint8_t *v = raw + at + 4u;
            const uint32_t n = u16(raw + at + 2u);
            if (u16(raw + at) == 1u) march = is(v, n, "march");
            if (u16(raw + at) == 3u && entries == 0u) CHECK(is(v, n, "ə'stɔniʃ"));
            if (u16(raw + at) == 2u && march) CHECK(is(v, n, "March"));
            if (u16(raw + at) == 4u && march && marches == 1u) CHECK(is(v, n, "n. 行军, 进行曲\nvi. 进军"));
        }
        CHECK(at == stop);
        if (march) ++marches;
    }
    CHECK(entries == u32(file + 0x0C) && entries == 14u && marches == 2u);
    free(raw);
    free(file);
    printf("dictionary tests passed\n");
    return 0;
}
