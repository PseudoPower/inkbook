#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ikb/ikb_codec.h"

#ifndef IKB_TESTDATA_DIR
#define IKB_TESTDATA_DIR "tests/testdata"
#endif

/* Provided by each fuzz_*.c target */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
size_t ikb_fuzz_build_seeds(const char *testdata_dir, uint8_t **out_seeds, size_t *out_lens, size_t max_seeds);

static uint32_t xorshift32(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr64(uint8_t *p, uint64_t v) {
    wr32(p, (uint32_t)(v & 0xFFFFFFFFull));
    wr32(p + 4, (uint32_t)(v >> 32));
}

/* Re-seal CRCs on half of mutated inputs so deep parser logic (LZ4, PackBits,
 * Spans, Footnotes, Images, TLV, TOC, Cover, Index) is heavily fuzzed! */
static void smart_reseal_crcs(uint8_t *buf, size_t len, uint32_t mask) {
    if (len >= 64u && memcmp(buf, "IKC1", 4u) == 0) {
        if ((mask & 1u) != 0u) {
            wr32(buf + 0x0Cu, (uint32_t)len);
        }
        uint32_t mt_sz = rd32(buf + 0x10u);
        if ((mask & 2u) != 0u && mt_sz >= 64u && mt_sz <= len) {
            uint32_t mt_crc = (mt_sz > 64u) ? ikb_crc32(buf + 64u, mt_sz - 64u) : 0u;
            wr32(buf + 0x3Cu, mt_crc);
        }
        wr32(buf + 0x38u, ikb_crc32(buf, 56u));
    } else if (len >= 96u && memcmp(buf, "IKB1", 4u) == 0) {
        if ((mask & 1u) != 0u) {
            wr64(buf + 0x10u, (uint64_t)len);
        }
        uint64_t m_off = rd64(buf + 0x18u);
        uint32_t m_sz  = rd32(buf + 0x20u);
        if ((mask & 2u) != 0u && m_sz > 0u && m_off <= len && m_sz <= len - m_off) {
            wr32(buf + 0x24u, ikb_crc32(buf + m_off, m_sz));
        }
        uint64_t c_off = rd64(buf + 0x28u);
        uint32_t c_sz  = rd32(buf + 0x30u);
        if ((mask & 4u) != 0u && c_sz > 0u && c_off <= len && c_sz <= len - c_off) {
            wr32(buf + 0x34u, ikb_crc32(buf + c_off, c_sz));
        }
        uint64_t t_off = rd64(buf + 0x38u);
        uint32_t t_sz  = rd32(buf + 0x40u);
        if ((mask & 8u) != 0u && t_sz > 0u && t_off <= len && t_sz <= len - t_off) {
            wr32(buf + 0x44u, ikb_crc32(buf + t_off, t_sz));
        }
        uint64_t i_off = rd64(buf + 0x48u);
        uint32_t i_sz  = rd32(buf + 0x50u);
        if ((mask & 16u) != 0u && i_sz > 0u && i_off <= len && i_sz <= len - i_off) {
            wr32(buf + 0x54u, ikb_crc32(buf + i_off, i_sz));
        }
        wr32(buf + 0x5Cu, ikb_crc32(buf, 92u));
    }
}

int main(int argc, char **argv) {
    uint32_t iterations = 36000u;
    if (argc > 1) {
        unsigned long custom = strtoul(argv[1], NULL, 10);
        if (custom > 0ul && custom <= 10000000ul) {
            iterations = (uint32_t)custom;
        }
    }

    uint8_t *seeds[8];
    size_t seed_lens[8];
    memset(seeds, 0, sizeof(seeds));
    memset(seed_lens, 0, sizeof(seed_lens));

    size_t seed_count = ikb_fuzz_build_seeds(IKB_TESTDATA_DIR, seeds, seed_lens, 8u);
    if (seed_count == 0u) {
        fprintf(stderr, "error: fuzz_runner failed to load any seed corpus from %s\n", IKB_TESTDATA_DIR);
        return 1;
    }

    /* Run unmutated seeds and empty/tiny inputs first */
    uint8_t empty_byte = 0u;
    (void)LLVMFuzzerTestOneInput(&empty_byte, 0u);
    for (size_t s = 0u; s < seed_count; s++) {
        (void)LLVMFuzzerTestOneInput(seeds[s], seed_lens[s]);
        /* Also test every prefix truncation of each seed! */
        for (size_t cut = 1u; cut < seed_lens[s]; cut += (seed_lens[s] > 256u ? 3u : 1u)) {
            (void)LLVMFuzzerTestOneInput(seeds[s], cut);
        }
    }

    size_t max_len = 4096u;
    for (size_t s = 0u; s < seed_count; s++) {
        if (seed_lens[s] + 256u > max_len) {
            max_len = seed_lens[s] + 256u;
        }
    }
    uint8_t *work = (uint8_t *)malloc(max_len);
    if (work == NULL) {
        for (size_t s = 0u; s < seed_count; s++) free(seeds[s]);
        return 1;
    }

    uint32_t rng = 0x9E3779B9u;
    for (uint32_t iter = 0u; iter < iterations; iter++) {
        size_t sidx = (size_t)(xorshift32(&rng) % (uint32_t)seed_count);
        size_t cur_len = seed_lens[sidx];
        memcpy(work, seeds[sidx], cur_len);

        uint32_t num_ops = (xorshift32(&rng) % 5u) + 1u;
        for (uint32_t op = 0u; op < num_ops && cur_len > 0u; op++) {
            uint32_t kind = xorshift32(&rng) % 6u;
            size_t pos = (size_t)(xorshift32(&rng) % (uint32_t)cur_len);

            if (kind == 0u) {
                /* Single bit flip */
                work[pos] ^= (uint8_t)(1u << (xorshift32(&rng) & 7u));
            } else if (kind == 1u) {
                /* Random byte overwrite */
                work[pos] = (uint8_t)(xorshift32(&rng) & 0xFFu);
            } else if (kind == 2u && pos + 4u <= cur_len) {
                /* Interesting u32 boundary values */
                static const uint32_t k_interesting[] = {
                    0u, 1u, 3u, 4u, 12u, 13u, 16u, 63u, 64u, 95u, 96u,
                    255u, 256u, 0x7FFFFFFFu, 0xFFFFFFFCu, 0xFFFFFFFFu
                };
                uint32_t iv = k_interesting[xorshift32(&rng) % (sizeof(k_interesting) / sizeof(k_interesting[0]))];
                wr32(work + pos, iv);
            } else if (kind == 3u && cur_len > 4u) {
                /* Truncate or delete slice */
                size_t del = (size_t)(xorshift32(&rng) % 16u) + 1u;
                if (pos + del < cur_len) {
                    memmove(work + pos, work + pos + del, cur_len - (pos + del));
                    cur_len -= del;
                } else {
                    cur_len = pos;
                }
            } else if (kind == 4u && cur_len + 16u <= max_len) {
                /* Insert repeated bytes (e.g. 0xFF extension bomb or 0x00) */
                size_t ins = (size_t)((xorshift32(&rng) % 12u) + 1u);
                uint8_t fill = (xorshift32(&rng) & 1u) ? 0xFFu : 0x00u;
                memmove(work + pos + ins, work + pos, cur_len - pos);
                memset(work + pos, (int)fill, ins);
                cur_len += ins;
            } else {
                /* Small arithmetic delta on u16/u32 */
                int32_t delta = (int32_t)(xorshift32(&rng) % 17u) - 8;
                work[pos] = (uint8_t)((int32_t)work[pos] + delta);
            }
        }

        if ((iter & 1u) != 0u && cur_len > 0u) {
            smart_reseal_crcs(work, cur_len, xorshift32(&rng));
        }

        (void)LLVMFuzzerTestOneInput(work, cur_len);
    }

    free(work);
    for (size_t s = 0u; s < seed_count; s++) {
        free(seeds[s]);
    }
    printf("fuzz_runner completed %u deterministic mutations cleanly\n", iterations);
    return 0;
}
