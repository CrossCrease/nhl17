// Offline CPU profile validation only.
//
// The includer defines RCP_MODEL_RCP_TABLE (4096 entries, results for x in [1,2)) and
// RCP_MODEL_RSQRT_TABLE (8192 entries, results for x in [1,4)) before including this file.

#ifndef CROSSCREASE_RCP_MODEL_H
#define CROSSCREASE_RCP_MODEL_H

#include <stdint.h>

static inline uint32_t ModelRcp(uint32_t x) {
    const uint32_t sign = x & 0x80000000u;
    const int e = (int)((x >> 23) & 0xff);
    if (e == 0) return sign | 0x7f800000u;   // zero and denormals count as zero: infinity
    if (e == 255) return sign;               // infinity: zero
    const uint32_t ref = RCP_MODEL_RCP_TABLE[(x >> 11) & 0xfff];
    const int out_e = (int)((ref >> 23) & 0xff) - (e - 127);
    if (out_e <= 0) return sign;             // denormal results are flushed to zero
    return sign | ((uint32_t)out_e << 23) | (ref & 0x7fffffu);
}

static inline uint32_t ModelRsqrt(uint32_t x) {
    const uint32_t sign = x & 0x80000000u;
    const int e = (int)((x >> 23) & 0xff);
    if (e == 0) return sign | 0x7f800000u;   // +-0 and denormals: +-infinity
    if (sign) return 0xffc00000u;            // negative: default NaN
    if (e == 255) return 0;                  // +infinity: +0
    const int odd = (e & 1) ? 0 : 1;         // exponent - 127 is odd: x lies in [2,4) * 4^k
    const uint32_t ref = RCP_MODEL_RSQRT_TABLE[((uint32_t)odd << 12) | ((x >> 11) & 0xfff)];
    const int k = (e - 127 - odd) / 2;       // exact: e - 127 - odd is even
    return ((uint32_t)((int)((ref >> 23) & 0xff) - k) << 23) | (ref & 0x7fffffu);
}

#endif
