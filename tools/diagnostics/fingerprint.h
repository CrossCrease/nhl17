// SPDX-License-Identifier: GPL-2.0-or-later
static uint64_t mix(uint64_t hash, uint32_t v) {
    return (hash ^ v) * 1099511628211ull;
}

static uint32_t next_bits(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *state = x;
}

static void fingerprint(unsigned mode, int half) {
    static const uint32_t edges[] = {
        0, 0x80000000, 1, 0x80000001, 0x007fffff, 0x00800000, 0x80800000, 0x3f800000,
        0xbf800000, 0x7f7fffff, 0xff7fffff, 0x7f800000, 0xff800000, 0x7fc00042,
        0x7f800123, 0xffc00123, 0x3f000000, 0x3f800001, 0x3f7fffff, 0x33800000
    };
    static const char *names[] = {"add", "sub", "mul", "div", "sqrt", "min", "max", "hadd",
                                  "round", "rcp", "rsqrt", "half"};
    for (unsigned op = 0; op < 11 + half; ++op) {
        uint32_t seed = 0x71e592da;
        uint64_t hash = 14695981039346656037ull;
        _mm_setcsr(mode);
        for (unsigned i = 0; i < 65536; i += 4) {
            uint32_t a[4], b[4], out[4];
            for (unsigned j = 0; j < 4; ++j) {
                unsigned k = i + j;
                a[j] = next_bits(&seed);
                b[j] = next_bits(&seed);
                if (k < 400) {
                    a[j] = edges[k / 20];
                    b[j] = edges[k % 20];
                } else if (k & 1) {
                    a[j] = (a[j] & 0x87ffffff) | 0x38000000;
                    b[j] = (b[j] & 0x87ffffff) | 0x38000000;
                }
            }
            __m128 x, y, z;
            memcpy(&x, a, 16);
            memcpy(&y, b, 16);
#define BINARY(inst) __asm__ volatile(inst " %2,%1,%0" : "=x"(z) : "x"(x), "x"(y))
#define UNARY(inst) __asm__ volatile(inst " %1,%0" : "=x"(z) : "x"(x))
            switch (op) {
            case 0: BINARY("vaddps"); break;
            case 1: BINARY("vsubps"); break;
            case 2: BINARY("vmulps"); break;
            case 3: BINARY("vdivps"); break;
            case 4: UNARY("vsqrtps"); break;
            case 5: BINARY("vminps"); break;
            case 6: BINARY("vmaxps"); break;
            case 7: BINARY("vhaddps"); break;
            case 8: UNARY("vroundps $4,"); break;
            case 9: UNARY("vrcpps"); break;
            case 10: UNARY("vrsqrtps"); break;
            default: UNARY("vcvtps2ph $4,"); break;
            }
#undef UNARY
#undef BINARY
            memcpy(out, &z, 16);
            for (int j = 0; j < 4; ++j)
                hash = mix(hash, out[j]);
        }
        unsigned flags = _mm_getcsr() & 63;
        _mm_setcsr(0x1f80);
        printf("%04x-%s %016llx-%02x\n", mode, names[op], (unsigned long long)hash, flags);
    }
}

static void extended(void) {
    int r[4];
    __cpuid(r, 1);
    int half = (r[2] >> 29) & 1;
    printf("signature %08x\nleaf1-ecx %08x\nleaf1-edx %08x\n", r[0], r[2], r[3]);
    __cpuidex(r, 7, 0);
    printf("leaf7-ebx %08x\nleaf7-ecx %08x\nleaf7-edx %08x\n", r[1], r[2], r[3]);
    __cpuid(r, 0x80000001);
    printf("extended-ecx %08x\nextended-edx %08x\n", r[2], r[3]);
    printf("xcr0 %016llx\n", (unsigned long long)_xgetbv(0));
    const unsigned modes[] = {0x1f80, 0x9fc0, 0x1fc0, 0x9f80, 0x3f80, 0x5f80, 0x7f80};
    for (unsigned i = 0; i < sizeof(modes)/sizeof(modes[0]); ++i)
        fingerprint(modes[i], half);
}
