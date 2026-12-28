// Texture storage against shapes the original NVN driver gives (digitalhivehub ran Tears of the Kingdom's driver under emulation, nxnative PR #11; MacNativeGames 3c482a7):
// cube array depth counts layer-faces, packaged byte 0 = block height (low nibble) and block depth (high nibble), linear storage (LINEAR or LINEAR_RENDER_TARGET alone)
// counts pixel rows, also for BC. pkg is the first 12 layout bits + 1 (0 = automatic), as nvn_texdesc stores it. The MINIMAL_LAYOUT shapes (flag 0x200) are the driver's from PR #11's t_tex,
// the array and packaged ones from TotK 1.2.1's driver (sdk b9046c31, GitHub issue #183): automatic blocks only when they add no padding to the layer, else 1 GOB. The sparse (flag 0x20) shapes are block heights read off a game's guest bytes instead: a sparse texture at least one 64 KB tile wide and high
// takes its tile's block height (384x384 DXT5, 1350x270 BGRA8), a smaller one keeps the automatic one (192x160 DXT5 and 384x384 DXT1, Yoshi's Crafted World)
#include <stdio.h>
#include "../nvn/nvn_tex.h"

typedef struct { const char *what; int target, format, flags; unsigned w, h, depth, levels, stride; int pkg; uint64_t size, layer, off1; unsigned align, th, td; } shape_t;
static const shape_t driver[] = {
    // Original Bayonetta Origins SDK arithmetic oracle: H3/D0/W4, no SPARSE flag.
    {"packaged ASTC6x6 W4 paper", 1,0x7d,4,2052,1026,1,1,0,0x404,0x120000,0x120000,0,512,3,0},
    {"packaged ASTC6x6 W0 negative control", 1,0x7d,4,2052,1026,1,1,0,4,0x102000,0x102000,0,512,3,0},
    {"packaged ASTC6x6 W4 mip tail", 1,0x7d,4,2052,1026,1,8,0,0x404,0x19dc00,0x19dc00,0x120000,512,3,0},
    {"packaged ASTC6x6 W4 cube tail alignment", 8,0x7d,4,1024,1024,6,8,0,0x404,0x540000,0xe0000,0x90000,512,3,0},
    {"packaged ASTC6x6 W4 array tail alignment", 4,0x7d,4,2052,1026,3,8,0,0x404,0x4e0000,0x1a0000,0x120000,512,3,0},
    {"cube array RGBA8 4x4 depth 6",                9, 0x25, 0,    4, 4, 6, 1, 0, 0,         3072, 512, 0, 512, 0, 0},
    {"cube array RGBA8 64x64 depth 12, 7 levels",   9, 0x25, 0,    64, 64, 12, 7, 0, 0,      294912, 24576, 16384, 512, 3, 0},
    {"packaged 3D BC4 64^3, 7 levels, byte 0x40",   2, 0x49, 0,    64, 64, 64, 7, 0, 0x41,   163328, 163328, 131072, 512, 0, 4},
    {"packaged 3D RGBA8 32^3, byte 0x00",           2, 0x25, 0,    32, 32, 32, 1, 0, 0x01,   131072, 131072, 0, 512, 0, 0},
    {"packaged 3D RGBA8 32^3, byte 0x12",           2, 0x25, 0,    32, 32, 32, 1, 0, 0x13,   131072, 131072, 0, 512, 2, 1},
    {"packaged 2D RGBA8 64x64, byte 0x13",          1, 0x25, 0,    64, 64, 1, 1, 0, 0x14,    16384, 16384, 0, 512, 3, 0},
    {"linear RT RGBA8 260x260 stride 1152",         1, 0x25, 0x40, 260, 260, 1, 1, 1152, 0,  299520, 299520, 0, 128, 0, 0},
    {"linear RT RGBA8 1x1 stride 128",              1, 0x25, 0x40, 1, 1, 1, 1, 128, 0,       128, 128, 0, 128, 0, 0},
    {"linear BC1 64x64 stride 128",                 1, 0x42, 0x10, 64, 64, 1, 1, 128, 0,     8192, 8192, 0, 32, 0, 0},
    {"minimal RG8 260x260, 9 levels",               1, 0x0d, 0x200, 260, 260, 1, 9, 0, 0,   214528, 214528, 152064, 512, 0, 0},
    {"minimal RGB565 320x320 (Depths)",             1, 0x3c, 0x200, 320, 320, 1, 1, 0, 0,   204800, 204800, 0, 512, 0, 0},
    {"minimal RGB5A1 320x320 (Depths)",             1, 0x3b, 0x200, 320, 320, 1, 1, 0, 0,   204800, 204800, 0, 512, 0, 0},
    {"minimal RGBA8 64x128, no padding: automatic", 1, 0x25, 0x200, 64, 128, 1, 1, 0, 0,    32768, 32768, 0, 512, 4, 0},
    {"minimal R8 8x1920, 11 levels",                1, 0x01, 0x200, 8, 1920, 1, 11, 0, 0,   246784, 246784, 122880, 512, 0, 0},
    {"minimal 3D RGBA8 64x64x8: automatic",         2, 0x25, 0x200, 64, 64, 8, 1, 0, 0,     131072, 131072, 0, 512, 0, 3},
    {"minimal 3D RGBA8 64x64x9",                    2, 0x25, 0x200, 64, 64, 9, 1, 0, 0,     147456, 147456, 0, 512, 0, 0},
    {"minimal 2D array RGBA8 64x64x3, 7 levels",    4, 0x25, 0x200, 64, 64, 3, 7, 0, 0,     70656, 23552, 16384, 512, 0, 0},
    {"minimal RGB565 320x320, packaged byte 0x04",  1, 0x3c, 0x200, 320, 320, 1, 1, 0, 5,   245760, 245760, 0, 512, 4, 0},
    {"sparse DXT5 192x160, under a tile",           1, 0x48, 0x20, 192, 160, 1, 1, 0, 0,     0x10000, 0x10000, 0, 0x10000, 2, 0},
    {"sparse DXT1 384x384, narrower than a tile",   1, 0x45, 0x20, 384, 384, 1, 1, 0, 0,     0x20000, 0x20000, 0, 0x10000, 4, 0},
    {"sparse DXT5 384x384, a tile wide",            1, 0x48, 0x20, 384, 384, 1, 1, 0, 0,     0x40000, 0x40000, 0, 0x10000, 3, 0},
    {"sparse BGRA8 1350x270",                       1, 0x9c, 0x20, 1350, 270, 1, 1, 0, 0,    0x210000, 0x210000, 0, 0x10000, 4, 0},
};

int main(void) {
    int fail = 0, n = (int)(sizeof driver / sizeof *driver);
    for (int i = 0; i < n; i++) {
        const shape_t *c = &driver[i];
        nvn_texdesc d = {.target = c->target, .format = c->format, .flags = c->flags, .width = c->w, .height = c->h, .depth = c->depth, .levels = c->levels, .stride = c->stride, .pkg_layout = c->pkg};
        nvn_texlayout l; nvn_tex_layout(&d, &l);
        uint64_t off1 = c->levels > 1 ? nvn_tex_level_offset(&d, 1) : 0;
        if (l.size != c->size || l.layer_size != c->layer || off1 != c->off1 || l.align != c->align || l.tileH != c->th || l.tileD != c->td) {
            fail++;
            printf("FAIL %s: size %llu layer %llu level 1 at %llu align %u block %u/%u; driver %llu %llu %llu %u %u/%u\n", c->what, (unsigned long long)l.size, (unsigned long long)l.layer_size,
                   (unsigned long long)off1, l.align, l.tileH, l.tileD, (unsigned long long)c->size, (unsigned long long)c->layer, (unsigned long long)c->off1, c->align, c->th, c->td);
        }
    }
    nvn_texdesc icon = {.target = 1, .format = 0x48, .flags = 0x20, .width = 192, .height = 160, .depth = 1, .levels = 1};
    uint32_t tw, th, td; int tiled = nvn_tex_sparse_tiles(&icon, &tw, &th, &td);
    if (tw != 256 || th != 256 || tiled) { fail++; printf("FAIL sparse DXT5 192x160: tile %ux%u texels, %d tiled levels; want 256x256, 0\n", tw, th, tiled); }
    // Storage classes. Both versions: buffer, linear and linear render targets -> NVN_STORAGE_CLASS_BUFFER (0x100), even with COMPRESSIBLE set.
    // Maxwell (NVN1): non-compressible block-linear -> 0x1FE; compressible -> one class per depth/stencil format, color bpb and sample count (0 == 1).
    // Ampere (NVN2): non-compressible block-linear -> 0x100; compressible depth/stencil -> 0x120 and color -> 0x140, whatever the bpb, sRGB or samples.
    nvn_texdesc sc_buf = {.target = 0xA, .format = 0x25}, sc_lin = {.target = 1, .format = 0x25, .flags = 0x10}, sc_lrt = {.target = 1, .format = 0x25, .flags = 0x40};
    nvn_texdesc sc_buf_c = {.target = 0xA, .format = 0x25, .flags = 0x8}, sc_lin_c = {.target = 1, .format = 0x25, .flags = 0x18}, sc_lrt_c = {.target = 1, .format = 0x25, .flags = 0x48};
    nvn_texdesc sc_rgba = {.target = 1, .format = 0x25}, sc_bc7 = {.target = 1, .format = 0x4d};
    nvn_texdesc sc_crt = {.target = 1, .format = 0x25, .flags = 0x8}, sc_crt_srgb = {.target = 1, .format = 0x38, .flags = 0x8};
    nvn_texdesc sc_c8 = {.target = 1, .format = 0x29, .flags = 0x8}, sc_c16 = {.target = 1, .format = 0x2e, .flags = 0x8};
    nvn_texdesc sc_dlo = {.target = 1, .format = 0x31, .flags = 0x8}, sc_drt = {.target = 1, .format = 0x34, .flags = 0x8}, sc_dhi = {.target = 1, .format = 0x36, .flags = 0x8};
    nvn_texdesc sc_ms1 = sc_crt, sc_ms2 = sc_crt, sc_ms4 = sc_crt, sc_ms8 = sc_crt, sc_dms4 = sc_drt;
    sc_ms1.samples = 1; sc_ms2.samples = 2; sc_ms4.samples = 4; sc_ms8.samples = 8; sc_dms4.samples = 4;
    sc_ms2.target = sc_ms4.target = sc_ms8.target = sc_dms4.target = 5;
    const nvn_texdesc *pitch[] = {&sc_buf, &sc_lin, &sc_lrt, &sc_buf_c, &sc_lin_c, &sc_lrt_c};
    const nvn_texdesc *color[] = {&sc_crt, &sc_crt_srgb, &sc_c8, &sc_c16, &sc_ms1, &sc_ms2, &sc_ms4, &sc_ms8};
    const nvn_texdesc *depth[] = {&sc_dlo, &sc_drt, &sc_dhi, &sc_dms4};
    int pl_ok = 1;
    for (int v = 0; v < 2; v++)
        for (size_t i = 0; i < sizeof pitch / sizeof *pitch; i++) {
            int c = nvn_tex_storage_class(pitch[i], v);
            if (c != 0x100) { pl_ok = 0; printf("FAIL storage classes: nvn2=%d pitch-linear #%zu = %#x, want 0x100\n", v, i, c); }
        }
    if (!pl_ok) fail++;
    int m_rgba = nvn_tex_storage_class(&sc_rgba, 0), m_bc7 = nvn_tex_storage_class(&sc_bc7, 0);
    int m_crt = nvn_tex_storage_class(&sc_crt, 0), m_srgb = nvn_tex_storage_class(&sc_crt_srgb, 0), m_c8 = nvn_tex_storage_class(&sc_c8, 0), m_c16 = nvn_tex_storage_class(&sc_c16, 0);
    int m_dlo = nvn_tex_storage_class(&sc_dlo, 0), m_drt = nvn_tex_storage_class(&sc_drt, 0), m_dhi = nvn_tex_storage_class(&sc_dhi, 0);
    int m_ms1 = nvn_tex_storage_class(&sc_ms1, 0), m_ms2 = nvn_tex_storage_class(&sc_ms2, 0), m_ms4 = nvn_tex_storage_class(&sc_ms4, 0), m_ms8 = nvn_tex_storage_class(&sc_ms8, 0);
    int m1_ok = m_rgba == 0x1FE && m_bc7 == 0x1FE &&
                m_crt != 0x100 && m_crt != 0x1FE && m_crt == m_srgb && m_c8 != m_crt && m_c16 != m_c8 && m_c16 != m_crt &&
                m_drt != 0x100 && m_drt != 0x1FE && m_drt != m_crt && m_dlo != m_drt && m_dhi != m_drt && m_dlo != m_dhi && m_dlo != m_crt && m_dhi != m_crt &&
                m_ms1 == m_crt && m_ms1 != m_ms2 && m_ms2 != m_ms4 && m_ms4 != m_ms8 && m_ms1 != m_ms4 && m_ms1 != m_ms8 && m_ms2 != m_ms8;
    if (!m1_ok) { fail++; printf("FAIL storage classes (NVN1): rgba=%#x bc7=%#x c4/srgb/8/16=%#x/%#x/%#x/%#x d31/34/36=%#x/%#x/%#x ms1/2/4/8=%#x/%#x/%#x/%#x\n",
                                 m_rgba, m_bc7, m_crt, m_srgb, m_c8, m_c16, m_dlo, m_drt, m_dhi, m_ms1, m_ms2, m_ms4, m_ms8); }
    int n2_ok = 1, n_rgba = nvn_tex_storage_class(&sc_rgba, 1), n_bc7 = nvn_tex_storage_class(&sc_bc7, 1);
    if (n_rgba != 0x100 || n_bc7 != 0x100) { n2_ok = 0; printf("FAIL storage classes (NVN2): non-compressible rgba=%#x bc7=%#x, want 0x100\n", n_rgba, n_bc7); }
    for (size_t i = 0; i < sizeof color / sizeof *color; i++) {
        int c = nvn_tex_storage_class(color[i], 1);
        if (c != 0x140) { n2_ok = 0; printf("FAIL storage classes (NVN2): compressible color #%zu = %#x, want 0x140\n", i, c); }
    }
    for (size_t i = 0; i < sizeof depth / sizeof *depth; i++) {
        int c = nvn_tex_storage_class(depth[i], 1);
        if (c != 0x120) { n2_ok = 0; printf("FAIL storage classes (NVN2): compressible depth/stencil #%zu = %#x, want 0x120\n", i, c); }
    }
    if (!n2_ok) fail++;
    printf("t_tex_layout: %d of %d shapes match\n", n + 4 - fail, n + 4);
    return fail != 0;
}
