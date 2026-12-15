// Donkey Kong Bananza's decoration draw distance (DM_DKB_DECO, hle_fs.c deco_pct): the ClusteredRendering archives patched in memory. No host state:
// tests/dkb_deco_test.c runs it on a made-up archive
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static uint32_t dd_rd24(const uint8_t *b) { return b[0] | b[1] << 8 | (uint32_t)b[2] << 16; }
static uint32_t dd_rd32(const uint8_t *b) { uint32_t v; memcpy(&v, b, 4); return v; }
// The float values in BYML b (version 2+, little-endian) whose key is n0 or n1, scaled by mul or set to set (set >= 0): their number, -1 for a malformed BYML
static int dd_byml(uint8_t *b, size_t n, const char *n0, const char *n1, float mul, float set) {
    if (n < 16 || memcmp(b, "YB", 2)) return -1;
    uint32_t kt = dd_rd32(b + 4), root = dd_rd32(b + 12);
    if (!root) return 0;
    if (kt + 8 > n || b[kt] != 0xC2) return -1;
    uint32_t nk = dd_rd24(b + kt + 1);
    if (kt + 8 + (uint64_t)nk * 4 > n) return -1;
    uint8_t *want = calloc(nk ? nk : 1, 1); if (!want) return -1;
    for (uint32_t k = 0; k < nk; k++) {
        uint32_t s = kt + dd_rd32(b + kt + 4 + k * 4);
        const char *nm[2] = {n0, n1};
        for (int j = 0; j < 2; j++) if (nm[j] && s < n && strlen(nm[j]) < n - s && !memcmp(b + s, nm[j], strlen(nm[j]) + 1)) want[k] = 1;
    }
    uint32_t stack[256]; int sp = 0, found = 0, steps = 0;
    stack[sp++] = root;
    while (sp) {
        uint32_t node = stack[--sp];
        if (++steps > 1 << 20 || node + 4 > n) goto bad;   // a cycle, or a node outside the file
        uint32_t cnt = dd_rd24(b + node + 1);
        if (b[node] == 0xC1) {   // dictionary: {key index:24, type:8, value:32} per entry
            if (node + 4 + (uint64_t)cnt * 8 > n) goto bad;
            for (uint32_t i = 0; i < cnt; i++) {
                uint8_t *e = b + node + 4 + i * 8; uint32_t key = dd_rd24(e);
                if (e[3] == 0xC0 || e[3] == 0xC1) { if (sp == 256) goto bad; stack[sp++] = dd_rd32(e + 4); }
                else if (e[3] == 0xD2 && key < nk && want[key]) { float f; memcpy(&f, e + 4, 4); f = set >= 0 ? set : f * mul; memcpy(e + 4, &f, 4); found++; }
            }
        } else if (b[node] == 0xC0) {   // array: cnt types, padded to 4, then cnt values
            uint32_t vals = node + 4 + ((cnt + 3) & ~3u);
            if (vals + (uint64_t)cnt * 4 > n) goto bad;
            for (uint32_t i = 0; i < cnt; i++)
                if (b[node + 4 + i] == 0xC0 || b[node + 4 + i] == 0xC1) { if (sp == 256) goto bad; stack[sp++] = dd_rd32(b + vals + i * 4); }
        } else goto bad;
    }
    free(want); return found;
bad:
    free(want); return -1;
}
// The SARC a (decompressed) patched in place for pct: every FarClipDistance (sys 0) or the two frustum margins (sys 1). The values changed, 0 when it is not the expected archive
static int dd_patch_archive(uint8_t *a, size_t n, int pct, int sys) {
    if (n < 32 || memcmp(a, "SARC", 4) || a[6] != 0xFF || a[7] != 0xFE || dd_rd32(a + 8) != n) return 0;
    uint32_t hdr = a[4] | a[5] << 8, data = dd_rd32(a + 12);
    if (hdr + 12 > n || memcmp(a + hdr, "SFAT", 4) || data > n) return 0;
    uint32_t count = a[hdr + 6] | a[hdr + 7] << 8, total = 0;
    if (hdr + 12 + (uint64_t)count * 16 > n) return 0;
    for (uint32_t k = 0; k < count; k++) {
        const uint8_t *e = a + hdr + 12 + k * 16; uint32_t lo = dd_rd32(e + 8), hi = dd_rd32(e + 12);
        if (lo > hi || hi > n - data) return 0;
        int got = sys ? (pct < 100 ? dd_byml(a + data + lo, hi - lo, "HorizontalFrustumExpansionPctg", "VerticalFrustumExpansionPctg", 1, 15 + (pct - 50) * 0.6f) : 0)
                      : dd_byml(a + data + lo, hi - lo, "FarClipDistance", NULL, pct / 100.0f, -1);
        if (got < 0) return 0;
        total += (uint32_t)got;
    }
    return sys && pct < 100 && total != 2 ? 0 : (int)total;   // the margins: exactly the two, else this is not the archive we know
}
