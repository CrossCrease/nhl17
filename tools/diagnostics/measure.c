// SPDX-License-Identifier: GPL-2.0-or-later
// CrossCrease offline CPU measurement. No files, network or game memory.
#include <immintrin.h>
#include <intrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fingerprint.h"

static uint32_t reciprocal[4096], root[8192];
#define RCP_MODEL_RCP_TABLE reciprocal
#define RCP_MODEL_RSQRT_TABLE root
#include "rcp_model.h"

static inline void measure(uint32_t first, uint32_t r[4], uint32_t s[4]) {
    __m128 x = _mm_castsi128_ps(_mm_setr_epi32(first, first + 1, first + 2, first + 3));
    __m128 a, b;
    __asm__ volatile ("vrcpps %1,%0" : "=x"(a) : "x"(x));
    __asm__ volatile ("vrsqrtps %1,%0" : "=x"(b) : "x"(x));
    memcpy(r, &a, sizeof(a));
    memcpy(s, &b, sizeof(b));
}

static int probe(unsigned signature) {
    int regs[4];
    char brand[49] = {0};
    __cpuid(regs, 0x80000000);
    if ((unsigned)regs[0] < 0x80000004u) return 1;
    for (int i = 0; i < 3; ++i) {
        __cpuid(regs, 0x80000002 + i);
        memcpy(brand + i * 16, regs, 16);
    }
    for (char *p = brand; *p; ++p)
        if (*p < 32 || *p > 126) return 1;
    for (size_t n = strlen(brand); n && brand[n - 1] == ' '; --n) brand[n - 1] = 0;
    printf("%s (%08x)\n", brand, signature);
    return 0;
}

int main(int argc, char **argv) {
    int regs[4];
    __cpuid(regs, 1);
    if (argc != 2 || (regs[2] & 0x18000000) != 0x18000000 || (_xgetbv(0) & 6) != 6)
        return 1;
    if (!strcmp(argv[1], "probe"))
        return probe(regs[0]);
    if (!strcmp(argv[1], "extended")) {
        extended();
        return 0;
    }
    if (strcmp(argv[1], "measure"))
        return 1;

    _mm_setcsr(0x1f80);
    uint32_t r[4], s[4];
    for (uint32_t i = 0; i < 8192; ++i) {
        measure(0x3f800000u + (i << 11), r, s);
        if (i < 4096)
            reciprocal[i] = r[0];
        root[i] = s[0];
    }
    uint64_t mismatches = 0;
    for (uint64_t group = 0; group < (1ull << 32); group += 2048) {
        uint32_t a = ModelRcp(group), b = ModelRsqrt(group);
        for (uint32_t i = 0; i < 2048; i += 4) {
            uint32_t first = (uint32_t)group + i;
            measure(first, r, s);
            for (unsigned lane = 0; lane < 4; ++lane) {
                uint32_t x = first + lane;
                int nan = (x & 0x7fffffffu) > 0x7f800000u;
                uint32_t quiet = x | 0x00400000u;
                mismatches += r[lane] != (nan ? quiet : a) || s[lane] != (nan ? quiet : b);
            }
        }
    }
    printf("%llu\n", (unsigned long long)mismatches);
    for (int i = 0; i < 4096; ++i)
        printf("%08x", reciprocal[i]);
    for (int i = 0; i < 8192; ++i)
        printf("%08x", root[i]);
    return 0;
}
