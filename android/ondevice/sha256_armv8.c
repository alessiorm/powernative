// The SHA-256 block function of CPython's _sha2 module with the CPU's SHA-256 instructions (build.sh links it in; the app ships no OpenSSL, so Python's hashlib uses
// _sha2, whose own block function is portable C: 0.42 GB/s on a Snapdragon 8 Gen 2, where these instructions reach 1.65). The split hashes every shader twice, the
// packer every library and module (docs/reference/packing.md). -DSHA256_WEAK: the declaration CPython's own Hacl_Hash_SHA2.c is compiled with (-include), which makes its
// definition weak, so that this one is linked and that file stays as it is.
#include <stdint.h>
#include "python_hacl_namespaces.h"

#ifdef SHA256_WEAK
__attribute__((weak)) void Hacl_Hash_SHA2_sha256_update_nblocks(uint32_t len, uint8_t *b, uint32_t *st);
#else
#include <arm_neon.h>
#ifdef __linux__
#include <sys/auxv.h>
#include <asm/hwcap.h>
#endif

void Hacl_Hash_SHA2_sha256_update_nblocks(uint32_t len, uint8_t *b, uint32_t *st);

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
    0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

// FIPS 180-4 in plain C, for a CPU without the instructions
static void blocks_c(uint32_t n, const uint8_t *b, uint32_t *st)
{
#define ROR(x, r) ((x) >> (r) | (x) << (32 - (r)))
    for (; n; n--, b += 64) {
        uint32_t w[64], s[8];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)b[4 * i] << 24 | (uint32_t)b[4 * i + 1] << 16 | (uint32_t)b[4 * i + 2] << 8 | b[4 * i + 3];
        for (int i = 16; i < 64; i++)
            w[i] = w[i - 16] + (ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] + (ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ w[i - 2] >> 10);
        for (int i = 0; i < 8; i++) s[i] = st[i];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = s[7] + (ROR(s[4], 6) ^ ROR(s[4], 11) ^ ROR(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + K[i] + w[i];
            uint32_t t2 = (ROR(s[0], 2) ^ ROR(s[0], 13) ^ ROR(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
            s[7] = s[6]; s[6] = s[5]; s[5] = s[4]; s[4] = s[3] + t1; s[3] = s[2]; s[2] = s[1]; s[1] = s[0]; s[0] = t1 + t2;
        }
        for (int i = 0; i < 8; i++) st[i] += s[i];
    }
#undef ROR
}

__attribute__((target("sha2"))) static void blocks_sha2(uint32_t n, const uint8_t *b, uint32_t *st)
{
    uint32x4_t abcd = vld1q_u32(st), efgh = vld1q_u32(st + 4);
    for (; n; n--, b += 64) {
        const uint32x4_t abcd0 = abcd, efgh0 = efgh;
        uint32x4_t w[4];
        for (int i = 0; i < 4; i++) w[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(b + 16 * i)));
#pragma clang loop unroll(full)   // else the schedule goes through the stack: 1.25 GB/s, not 1.65
        for (int i = 0; i < 16; i++) {   // four rounds each; w[i & 3] becomes the schedule's words 16 further on
            const uint32x4_t k = vaddq_u32(w[i & 3], vld1q_u32(K + 4 * i)), t = abcd;
            if (i < 12) w[i & 3] = vsha256su1q_u32(vsha256su0q_u32(w[i & 3], w[(i + 1) & 3]), w[(i + 2) & 3], w[(i + 3) & 3]);
            abcd = vsha256hq_u32(abcd, efgh, k);
            efgh = vsha256h2q_u32(efgh, t, k);
        }
        abcd = vaddq_u32(abcd, abcd0); efgh = vaddq_u32(efgh, efgh0);
    }
    vst1q_u32(st, abcd); vst1q_u32(st + 4, efgh);
}

static int has_sha2(void)
{
#ifdef __linux__
    return (getauxval(AT_HWCAP) & HWCAP_SHA2) != 0;
#else
    return 1;   // the unit test on an Apple silicon Mac
#endif
}

#ifdef SHA256_TEST   // dm/tools/tests/test_sha256_armv8.py: both block functions
void sha256_blocks_c(uint32_t n, const uint8_t *b, uint32_t *st) { blocks_c(n, b, st); }
#endif

void Hacl_Hash_SHA2_sha256_update_nblocks(uint32_t len, uint8_t *b, uint32_t *st)
{
    if (has_sha2()) blocks_sha2(len / 64, b, st);
    else blocks_c(len / 64, b, st);
}
#endif
