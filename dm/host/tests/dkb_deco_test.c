// cc -I.. dkb_deco_test.c && ./a.out: dkb_deco.h on a made-up SARC with two BYMLs (ModelSettings shape and SystemSettings shape)
#include "../dkb_deco.h"
#include <assert.h>
#include <stdio.h>

static size_t put32(uint8_t *b, size_t o, uint32_t v) { memcpy(b + o, &v, 4); return o + 4; }
static size_t put24t(uint8_t *b, size_t o, uint32_t v, uint8_t t) { b[o] = v; b[o + 1] = v >> 8; b[o + 2] = v >> 16; b[o + 3] = t; return o + 4; }
// A BYML: key table {k0, k1}, root dictionary {k0: float f0, k1: array [dictionary {k0: float f1}]}
static size_t byml(uint8_t *b, const char *k0, const char *k1, float f0, float f1) {
    memset(b, 0, 256); memcpy(b, "YB", 2); b[2] = 3;
    size_t kt = 16, o = kt;
    o = put24t(b, o, 2, 0); b[kt] = 0xC2; b[kt + 1] = 2; b[kt + 2] = 0; b[kt + 3] = 0;
    size_t offs = o; o += 12;
    size_t s0 = o; strcpy((char *)b + o, k0); o += strlen(k0) + 1; size_t s1 = o; strcpy((char *)b + o, k1); o += strlen(k1) + 1;
    put32(b, offs, s0 - kt); put32(b, offs + 4, s1 - kt); put32(b, offs + 8, o - kt);
    o = (o + 3) & ~3u; put32(b, 4, kt);
    size_t inner = o; b[o] = 0xC1; b[o + 1] = 1; o += 4; o = put24t(b, o, 0, 0xD2); memcpy(b + o, &f1, 4); o += 4;
    size_t arr = o; b[o] = 0xC0; b[o + 1] = 1; o += 4; b[o] = 0xC1; o += 4; o = put32(b, o, inner);
    size_t root = o; b[o] = 0xC1; b[o + 1] = 2; o += 4; o = put24t(b, o, 0, 0xD2); memcpy(b + o, &f0, 4); o += 4; o = put24t(b, o, 1, 0xC0); o = put32(b, o, arr);
    put32(b, 12, root);
    return o;
}
static size_t sarc(uint8_t *a, const uint8_t *m0, size_t n0, const uint8_t *m1, size_t n1) {
    memset(a, 0, 1024); memcpy(a, "SARC", 4); a[4] = 0x14; a[6] = 0xFF; a[7] = 0xFE;
    size_t hdr = 0x14; memcpy(a + hdr, "SFAT", 4); a[hdr + 4] = 12; a[hdr + 6] = 2;
    size_t data = (hdr + 12 + 32 + 8 + 255) & ~255u;
    put32(a, hdr + 12 + 8, 0); put32(a, hdr + 12 + 12, n0); put32(a, hdr + 28 + 8, 256); put32(a, hdr + 28 + 12, 256 + n1);
    memcpy(a + data, m0, n0); memcpy(a + data + 256, m1, n1);
    size_t n = data + 512; put32(a, 8, n); put32(a, 12, data); return n;
}
static float at(const uint8_t *a, size_t off) { float f; memcpy(&f, a + off, 4); return f; }
int main(void) {
    uint8_t m0[256], m1[256], a[1024];
    size_t n0 = byml(m0, "FarClipDistance", "Models", 400, 200), n1 = byml(m1, "FarClipDistance", "Other", 100, 700);
    size_t n = sarc(a, m0, n0, m1, n1);
    uint8_t keep[1024]; memcpy(keep, a, n);
    assert(dd_patch_archive(a, n, 50, 0) == 4);
    uint32_t data; memcpy(&data, a + 12, 4);
    int seen = 0; for (size_t i = data; i + 4 <= n; i += 4) { float f = at(a, i), g = at(keep, i); if (f != g) { assert(f == g / 2); seen++; } }
    assert(seen == 4);
    assert(dd_patch_archive(a, n, 50, 1) == 0);   // no frustum margins here: not the system archive
    size_t s0 = byml(m0, "HorizontalFrustumExpansionPctg", "VerticalFrustumExpansionPctg", 50, 50);
    uint8_t m2[256]; size_t s1 = byml(m2, "Unrelated", "AlsoUnrelated", 1, 1);
    // the system file holds each margin once: one BYML with both keys at the top level would carry the second inside the array; that is the shape too
    n = sarc(a, m0, s0, m2, s1);
    assert(dd_patch_archive(a, n, 50, 1) == 2);
    memcpy(&data, a + 12, 4); int fifteen = 0; for (size_t i = data; i + 4 <= n; i += 4) fifteen += at(a, i) == 15.0f;
    assert(fifteen == 2);
    a[0] = 'X'; assert(dd_patch_archive(a, n, 50, 0) == 0);
    puts("dkb_deco_test ok");
    return 0;
}
