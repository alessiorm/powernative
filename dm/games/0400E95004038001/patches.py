# Xenoblade Chronicles 2 - Nintendo Switch 2 Edition (0400E95004038001): observation gates for the game's own modules (dm/tools/patch_nso.py).
#
# v1114112 main (8bef68ed1eebc24bf7278040e63b83f6): the 3D scene camera and 2D layout viewports follow the picture's shape (Game settings > Aspect ratio / Screen shape;
# dm/host/android/xc2_wide.c). The site kind sits in the parameter's bits from 5 up:
#   0  ml::ScnRenderCam::update (main+0x7b8fec, str s0,[x19,#0x600]): s0 holds freshly computed aspect = w / h before storing to [x19,#0x600].
#   1  ml::ScnRenderCam::update (main+0x7b94c0, str s0,[x19,#0x604]): s0 holds freshly computed fovy_rad = [fw::Camera + 0x1f8] * pi/180 before storing to [x19,#0x604].
#   2  ml::LayoutRenderer SetViewport #1-#3 (main+0x924de4, 0x924e60, 0x924eec; stp s0,s1,[sp,#0x10] before bl #0x8eb180, x0 = sp+8): centers 16:9 screen targets in the middle 16:9.
#   3  ml::LayoutRenderer SetViewport #4-#5 (main+0x925104, 0x9251ec; stp s1,s2,[sp,#0x10] before bl #0x8eb180, x0 = sp+8): same centered 16:9 viewport for the (s1, s2) sites.
# Every original word is position independent and checked by the rewriter. The callback does nothing unless DM_VK_PICTURE_ASPECT is set to a shape other than 16:9.
_XC2_WIDE = 72   # OBS_XC2_WIDE in dm/host/dm.h
_xc2_asp = _XC2_WIDE | 0 << 13
_xc2_fov = _XC2_WIDE | 1 << 13
_xc2_ui_vp01 = _XC2_WIDE | 2 << 13
_xc2_ui_vp12 = _XC2_WIDE | 3 << 13

# v1114112 main (8bef68ed1eebc24bf7278040e63b83f6):
# - CUTS: nninitStartup (main+0x734f10) and nnMain (main+0x735040) both call main+0xbd7bf0 -> 0xbddb40 -> 0xb78ed0, which zeroes main+0x11cea90 and calls
#   AllocateAddressRegion(60 GB) without freeing the first 60 GB region. Inside a 64 GB alias region the second call fails, leaving [0x11ceab0] = 0 and crashing
#   with memset(0, 0, 0x20000) at main+0xb7a64c. Skip the duplicate call in nnMain (main+0x735040: bl #0xbd7bf0 -> nop). The next call (main+0xbd51e0) does not read x0.
CUTS = {
    '8bef68ed1eebc24bf7278040e63b83f6': [   # v1114112
        (0x735040, 'ec8a1294', '1f2003d5', 'nnMain: skip duplicate bl #0xbd7bf0 (60 GB address region already initialized by nninitStartup at 0x734f10)'),
    ],
}

OBS = {
    '8bef68ed1eebc24bf7278040e63b83f6': [   # v1114112
        (0x7b8fec, _xc2_asp, 'bd060260', 'ml::ScnRenderCam::update (str s0,[x19,#0x600]): s0 freshly computed aspect (w/h)'),
        (0x7b94c0, _xc2_fov, 'bd060660', 'ml::ScnRenderCam::update (str s0,[x19,#0x604]): s0 freshly computed fovy in radians for Vert+'),
        (0x924de4, _xc2_ui_vp01, '2d0207e0', 'ml::LayoutRenderer SetViewport #1 (stp s0,s1,[sp,#0x10]): x0=sp+8 viewport rect'),
        (0x924e60, _xc2_ui_vp01, '2d0207e0', 'ml::LayoutRenderer SetViewport #2 (stp s0,s1,[sp,#0x10]): x0=sp+8 viewport rect'),
        (0x924eec, _xc2_ui_vp01, '2d0207e0', 'ml::LayoutRenderer SetViewport #3 (stp s0,s1,[sp,#0x10]): x0=sp+8 viewport rect'),
        (0x925104, _xc2_ui_vp12, '2d020be1', 'ml::LayoutRenderer SetViewport #4 (stp s1,s2,[sp,#0x10]): x0=sp+8 viewport rect'),
        (0x9251ec, _xc2_ui_vp12, '2d020be1', 'ml::LayoutRenderer SetViewport #5 (stp s1,s2,[sp,#0x10]): x0=sp+8 viewport rect'),
    ],
}

# How general each patch is and could be (dm/tools/docs_patches.py "Binding", listed in docs/agents/game-patches.md)
BINDING = [
    {'what': 'skip duplicate 60 GB address region init in nnMain (already initialized by nninitStartup)',
     'now': 'build', 'goal': 'game', 'purpose': 'memory',
     'why': 'main+0x735040 repeats main+0x734f10 bl #0xbd7bf0, zeroing main+0x11cea90 and failing a second 60 GB AllocateAddressRegion inside the 64 GB alias region',
     'blocked': 'one build on hand (v1114112)',
     'checked': 'v1114112 crash log and disassembly, 2026-12-24: nnMain SIGSEGV at sdk+0x798ce8 lr=main+0xb7a650 memset(0,0,0x20000) with x12=[main+0x11ceab0]=0; 0x735044 (bl #0xbd51e0) does not read x0'},
    {'what': 'camera aspect and 2D layout viewports: 3D scene camera follows the picture shape (Hor+ wider, Vert+ narrower) and 2D UI stays centered in the middle 16:9 (Game settings > Aspect ratio / Screen shape)',
     'now': 'build', 'goal': 'game', 'purpose': 'rendering',
     'why': 'Monolith engine ml::ScnRenderCam and ml::LayoutRenderer are game-linked code at fixed offsets of this build',
     'blocked': 'one build on hand (v1114112); the camera update and LayoutRenderer SetViewport sites are plain code a function fingerprint could find',
     'checked': 'v1114112 by disassembly, 2026-12-24: every original word read from main (8bef68ed); ml::ScnRenderCam::update stores aspect at +0x600 (0x7b8fec) and fovy_rad at +0x604 (0x7b94c0) before the tanf calls at 0x7b95d0/0x7b95f4, and ml::LayoutRenderer calls SetViewport (0x8eb180) through five sites at 0x924de4..0x9251ec'},
]
