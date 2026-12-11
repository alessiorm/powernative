"""Pokopia 2.0.1 and 3.0.0 aspect and native 4:3 variant hooks, exact main NSO builds (_PLACES).

Base OBS gates (28, 29, 30|0..3, 30|6..7) feed dm/host/android/pkp_aspect.c:
- Without DM_PATCH_VARIANT, DM_PKP_ASPECT / DM_VK_PICTURE_ASPECT (Screen shape) drives
  world cameras and Screen shape UI scaling/anchoring (30|1..3, 30|6..7); 30|4..5 are no-ops.
- With DM_PATCH_VARIANT=43 (and VARIANT_CUTS['43'] applied to main), world cameras run at 4:3
  with T95 portrait-camera correction on 30|0, while 30|3..5 dispatch kg175 UI rules (pkp_ui43.c)
  and 30|1..2 are no-ops.
- Gates 30|6 and 30|7 (2.0.1 0xebecec / 0xebedd0) adjust event mask rects for both Screen shape and variant 43.
"""
import struct


def _b(frm, to):
    off = (to - frm) // 4
    assert -(1 << 25) <= off < (1 << 25)
    return 0x14000000 | (off & 0x3FFFFFF)


def _hx(words):
    return b''.join(struct.pack('<I', w) for w in words).hex()


# Each main build's places. 3.0.0's were found from 2.0.1's by the code around each one (every hook site is the same
# instruction, and the registers and struct offsets the callbacks read are the same): most of main moved by +0x1462a0,
# the camera submit by +0xba900, the event masks by +0xfb4e0, fitw by +0xc249c.
_PLACES = {
    # Ver. 2.0.1, update v655360
    '76a489f3bd3642fa5e18bd83d32c98ba': dict(
        cam_submit=0x08cc128, proj_entry=0x1f12130, persp_exit=0x1f12354, ortho_exit=0x1f1230c, batch=0x17b9804,
        pane_xform=0x1f72270, pre_bake=0x1f84fac, post_bake=0x1f84fb4, mask_stencil=0x0ebecec, mask_alpha=0x0ebedd0,
        fitw=0x09131a8, ystub=0x1f853dc, mtx=0x1f71dc0, text_end=0x2749480),
    # Ver. 3.0.0, update v720896 (.text ends at 0x288f600, read-only data at 0x2890000)
    '24b7f2793553d9d274609fdd0db4b90f': dict(
        cam_submit=0x0986a28, proj_entry=0x20583d0, persp_exit=0x20585f4, ortho_exit=0x20585ac, batch=0x18ffaa4,
        pane_xform=0x20b8510, pre_bake=0x20cb24c, post_bake=0x20cb254, mask_stencil=0x0fba1cc, mask_alpha=0x0fba2b0,
        fitw=0x09d5644, ystub=0x20cb67c, mtx=0x20b8060, text_end=0x288f600),
}


def _obs(p):
    return [
        (p['cam_submit'], 28, '398dc273', 'scene camera enters render view; x20 camera'),
        (p['proj_entry'], 29, 'aa0003f3', 'projection builder entry; x0 camera'),
        (p['persp_exit'], 30, '6d4123e9', 'perspective projection exit; x19 camera'),
        (p['ortho_exit'], 30 | 1 << 8, '6d4123e9', 'orthographic projection exit (the UI 2D cameras); x19 camera'),
        (p['batch'], 30 | 2 << 8, '52800028', '2D batch constants just stored (text in screen pixels); x8 the four words'),
        (p['pane_xform'], 30 | 3 << 8, 'f9401e68', 'ScreenLayout pane transform update, global matrix final, children next; x19 pane, x20 what changed'),
        (p['pre_bake'], 30 | 4 << 8, 'aa1f03e3', 'ScreenLayout pre-bake before the bake call; x0 scaleobj, x1 pane'),
        (p['post_bake'], 30 | 5 << 8, 'f9400288', 'ScreenLayout post-bake after the bake call; x19 scaleobj'),
        (p['mask_stencil'], 30 | 6 << 8, 'f9401108', 'event stencil mask quad rect before submit; x1 rect[4]'),
        (p['mask_alpha'], 30 | 7 << 8, 'f9400108', 'event alpha-mask quad rect before submit; x1 rect[4], x19 entry'),
    ]


OBS = {build: _obs(p) for build, p in _PLACES.items()}


# Three minimal cuts for variant 43 placed in the .text padding after the last code byte (TEXT_END .. the read-only segment;
# 2.0.1: 0x2749480..0x2749504 of 0x2749480..0x274a000, 3.0.0: 0x288f600..0x288f684 of 0x288f600..0x2890000):
# - fitw (cave +0x00): scales layout root scaleobj sy to 0.75 * s (leaves so+0x1c = 0.0f).
# - lite_ystub (cave +0x10): adds baked offset [x20, #0x1c] (0.0f outside OBS 30|4..5).
# - mtx_fix (cave +0x20): conjugates rotated local matrix by Sy = diag(1, k, 1) when 0.5 < k < 0.99.
def _cuts(p):
    c = p['text_end']
    fitw_cave = (0x1e2d1002, 0x1e220802, 0x6e0c0440, _b(c + 12, p['fitw'] + 4))
    ystub_cave = (0x1e260863, 0xbd401e86, 0x1e262863, _b(c + 0x10 + 12, p['ystub'] + 4))
    mtx_cave = (
        0xbd414a60, 0xbd414e61, 0x1e201822, 0x1e2c1003, 0x1e232040, 0x5400024d, 0x528e1489,
        0x72a7efa9, 0x1e270123, 0x1e232040, 0x540001aa, 0xbd400503, 0x1e220863, 0xbd000503,
        0xbd402503, 0x1e220863, 0xbd002503, 0xbd401103, 0x1e221863, 0xbd001103, 0xbd401903,
        0x1e221863, 0xbd001903, 0xb9410668, _b(c + 0x20 + 96, p['mtx'] + 4),
    )
    return [
        (p['fitw'], '00040c6e', _hx((_b(p['fitw'], c),)), '4:3 fitw root scaleobj sy = 0.75 * s'),
        (c, '00' * 16, _hx(fitw_cave), '4:3 fitw cave'),
        (p['ystub'], '6308261e', _hx((_b(p['ystub'], c + 0x10),)), '4:3 ScreenLayout bake additive y stub'),
        (c + 0x10, '00' * 16, _hx(ystub_cave), '4:3 lite_ystub cave reading [so+0x1c]'),
        (p['mtx'], '680641b9', _hx((_b(p['mtx'], c + 0x20),)), '4:3 rotated local matrix Sy conjugation'),
        (c + 0x20, '00' * 100, _hx(mtx_cave), '4:3 mtx_fix cave'),
    ]


VARIANT_CUTS = {'43': {build: _cuts(p) for build, p in _PLACES.items()}}

BINDING = [
    {'what': 'Pokopia camera aspect hooks in main v2.0.1 and v3.0.0', 'now': 'build',
     'goal': 'game', 'purpose': 'rendering',
     'checked': 'main 76a489f3bd3642fa5e18bd83d32c98ba (Fold 7 observation, 2026-11-11); '
                'main 24b7f2793553d9d274609fdd0db4b90f (places ported by surrounding code, original words checked, 2026-12-11)',
     'why': 'camera layout/offsets are specific to each game build',
     'blocked': 'future game builds require exact offset and original-word validation'},
    {'what': "Pokopia native 4:3 UI and camera variant (VARIANT_CUTS['43'] and OBS 30|3..5 in main v2.0.1 and v3.0.0)",
     'now': 'build', 'goal': 'game', 'purpose': 'rendering',
     'checked': 'main 76a489f3bd3642fa5e18bd83d32c98ba (kg175 disassembly & rewriter validation); '
                'main 24b7f2793553d9d274609fdd0db4b90f (the same sites found by surrounding code, caves at its .text end 0x288f600)',
     'why': 'hook offsets (_PLACES: fitw, ystub, mtx, pane transform, pre/post bake) and ScreenLayout pane offsets belong to each build',
     'blocked': 'future updates require offset and original-word validation'},
]