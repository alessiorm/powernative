// The profile's block-linear write-back target (game.tsv tiled_wb_target, game.py DM_GAME_TWB_TARGET_*; vka_tex.c twb_tgt_kind): one exact texture signature whose GPU renders
// are written back into its pool storage whatever DM_VK_TILED_WB is, for a picture a game renders for the CPU to read (a save's thumbnail), without writing back any other
// texture. Pure, so dm/host/tests/t_android_tiledwb.c tests it. Xenoblade Chronicles 3 - Nintendo Switch 2 Edition: the 320x180 format 0x25 IMAGE-only (flags 0x4) render
// target the game renders as its menu opens; without its write-back the CPU read zeros and the save slot showed a black thumbnail
#pragma once
#include <stdint.h>

typedef struct { uint32_t w, h, format, flags; } vka_twb_tgt;   // w 0: no target (the profile has no row)
typedef struct {
    int push_desc, color_level;     // V.push_desc; the write's render level (>= 0; another kind of write is < 0)
    int child, track, has_mem;      // a level child (its parent takes the write); tracked from its storage; storage-backed
    uint32_t samples, layers;
    int target_2d, whole, fmt_ok;   // a 2D target; image size = texture size; a colour format of one texel a block in a power of two of bytes
    int linear, sparse;             // texture flags
    int pool_live, pool_sparse, pool_no_cpu, pool_virtual;   // the pool: alive (its generation), and kinds the CPU cannot read
} vka_twb_tgt_in;

// The target's size, NVN format and texture flags, exactly. on: DM_VK_TILED_WB_TARGET (0 off, 1 on)
static inline int vka_twb_tgt_shape(const vka_twb_tgt *t, int on, uint32_t w, uint32_t h, uint32_t format, uint32_t flags) {
    return on > 0 && t->w && w == t->w && h == t->h && format == t->format && flags == t->flags;
}
// The rest of the rule (its shape matched): a render into level 0..31 of an untracked texture (a tracked one is DM_VK_TILED_WB's rule), not a level child, push descriptors,
// a plain 2D colour texture of one sample and one layer with storage, in a live pool the CPU can read. COMPRESSIBLE and IMAGE are allowed here (the shape names the flags)
static inline int vka_twb_tgt_hit(const vka_twb_tgt_in *in) {
    return in->push_desc && in->color_level >= 0 && in->color_level < 32 && !in->track && !in->child && in->has_mem && in->samples == 1 && in->layers == 1
        && in->target_2d && in->whole && in->fmt_ok && !in->linear && !in->sparse && in->pool_live && !in->pool_sparse && !in->pool_no_cpu && !in->pool_virtual;
}
