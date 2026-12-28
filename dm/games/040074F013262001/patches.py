# Xenoblade Chronicles 3 - Nintendo Switch 2 Edition (040074F013262001): changes and observation gates for the game's own modules (dm/tools/patch_nso.py).
# Nintendo SDK changes belong to dm/tools/sdk_patches.py.


def _hex(word):   # an instruction word as the bytes ctx.site compares
    return word.to_bytes(4, 'little').hex()


def _check(ctx, at, words):   # assert the original words the correction relies on; PC-relative words (bl) are left to the fingerprint, which names their callees
    for off, word in words: ctx.site(at + off, _hex(word))


def frame_time_steps(ctx):
    """Step the game's frame-time work by the measured frame time below 60 fps.

    The game runs at frame rate mode 60 and steps some work by fixed amounts, so
    below 60 fps it runs slower than real time. Three corrections, each whole or
    left out:
    - frame step (this function, on the 30 Hz tick frames): it stores the nominal
      step 1/mode at +0x8c and that times the scale +0xb0 at +0x90, which effects
      such as the title fire read. Store the measured frame time instead, clamped
      to [1/60, 1/15] s as the function already does for +0x94/+0x98.
    - environment player (another function, on tick frames): with its flag +0x79
      set it steps by rate x 30/mode. Use rate x min(dt, 1/30) x 30 (s9, which it
      already computes for its other path). The rate is kept, so a paused player
      stays paused; below 30 fps the game's own 1/30 clamp stays.
    - 30 Hz tick countdown (two functions): the caller clamps dt to 1/30 and the
      countdown loses a tick when dt is near 1/30 (a long frame restarts the
      period without its debt; a debt above one period refills twice). Let a
      long frame keep its debt, clamp dt to 1/15, and refill once, floored at
      0.5 ms, so the tick comes on the next frame. At most one tick a frame (the
      flag is a byte), and the accumulator stays in [0.5 ms, 1/30 s].
    Native frame targets need the two step corrections: at the game's own 30 fps
    interval the countdown keeps its time without its correction.
    """
    base, other = ctx.base, ctx.others
    # frame step: fcmp / b.mi / fdiv / fmov / fdiv / ldr / fmul -> fmaxnm s1,s2,s1 (the clamp), ldr s0,[x19,#0xb0], fmul s0,s0,s1, stp s1,s0,[x19,#0x8c], nop x3;
    # the stp s1,s0,[x19,#0x94] after them stays
    _check(ctx, base, [(0x64, 0x14000011),   # b +0xa8 (the mode-30 path enters at the stp +0x94)
                       (0x6c, 0x52911128), (0x70, 0x72a7b108), (0x74, 0x1e270101),   # s1 = 1/15
                       (0x78, 0x52911128), (0x7c, 0x72a79108),   # w8 = 1/60
                       (0x80, 0x1e212000), (0x84, 0x1e20cc22),   # s2 = min(dt, 1/15)
                       (0x88, 0x1e270101),   # s1 = 1/60
                       (0xa8, 0x2d128261)])   # stp s1,s0,[x19,#0x94]
    for off, old, new, why in ((0x8c, 0x1e212000, 0x1e216841, 'fmaxnm s1,s2,s1: the frame time clamped to [1/60, 1/15] s'),
                               (0x90, 0x54000084, 0xbd40b260, 'ldr s0,[x19,#0xb0]: the scale'),
                               (0x94, 0x1e221900, 0x1e210800, 'fmul s0,s0,s1: the scaled step'),
                               (0x98, 0x1e2e1001, 0x2d118261, 'stp s1,s0,[x19,#0x8c]: nominal and scaled step = the frame time'),
                               (0x9c, 0x1e201821, 0xd503201f, 'nop'), (0xa0, 0xbd40b260, 0xd503201f, 'nop'), (0xa4, 0x1e210800, 0xd503201f, 'nop')):
        ctx.site(base + off, _hex(old))
        ctx.put(base + off, [new], f'frame step follows the frame time: {why}')
    player = other.get('environment player')
    if player is not None:
        _check(ctx, player, [(0xe0, 0x52911128), (0xe4, 0x1e27d00a), (0xe8, 0x72a7a108), (0xec, 0x1e270101),   # s10 = 30, s1 = 1/30
                             (0xf0, 0x3941e668), (0xf4, 0x1e217800), (0xf8, 0x1e2a0809),   # the flag; s9 = min(dt, 1/30) x 30
                             (0x108, 0x1e220000), (0x10c, 0x1e201940),   # s0 = 30/mode
                             (0x1c4, 0x1e220000), (0x1c8, 0x1e27d001), (0x1d0, 0x1e201820), (0x1d8, 0x1e204100)])   # s0 = 30/mode; s0 = the rate
        for off, old, new in ((0x110, 0x1e200900, 0x1e290900), (0x1d4, 0x1e200901, 0x1e290901)):
            ctx.site(player + off, _hex(old))
            ctx.put(player + off, [new], 'environment player steps by the frame time: rate x min(dt, 1/30) x 30 (s9) for rate x 30/mode')
    countdown, clamp = other.get('tick countdown'), other.get('tick frame time clamp')
    if countdown is not None and clamp is not None:
        _check(ctx, countdown, [(0x64, 0x52911129), (0x68, 0x72a7a109),   # w9 = 1/30
                                (0x6c, 0x1e222000), (0x74, 0x1e270120),   # fcmp s0,s2 (dt against 32.83 ms); s0 = 1/30
                                (0x84, 0x52824de9), (0x88, 0x72a74069), (0x8c, 0x1e270123),   # s3 = 0.5 ms
                                (0xa0, 0x1e202821), (0xa8, 0x1e21ac01), (0xac, 0x1e232020), (0xb4, 0x14000002)])   # the refill, its compare, b to the store
        _check(ctx, clamp, [(0x3c, 0x52911128), (0x48, 0x1e217800)])   # mov w8,#0x8889; fminnm s0,s0,s1
        ctx.site(countdown + 0x70, _hex(0x5400024a)); ctx.site(countdown + 0xb0, _hex(0x54ffff89)); ctx.site(clamp + 0x40, _hex(0x72a7a108))
        ctx.put(countdown + 0x70, [0xd503201f], 'tick countdown: b.ge -> nop, a long frame keeps its debt')
        ctx.put(countdown + 0xb0, [0x1e236821], 'tick countdown: b.ls -> fmaxnm s1,s1,s3, one refill floored at 0.5 ms')
        ctx.put(clamp + 0x40, [0x72a7b108], 'tick countdown frame time clamp 1/30 -> 1/15 s (movk #0x3d88)')
    ctx.fps_ready = player is not None


# Checked on update v786432 (3.0.0, main d93b70bc): each function and its callees match exactly once. The step levels and the countdown were measured
# on one phone (README.md, Frame rate).
MATCH_STUBS = {'main': [
    {'name': 'frame-time steps below 60 fps', 'size': 352,
     'fingerprints': ['fbc42bcf1148972f8e0540c98ddeb332bd6dad532d046fabfa6570d1b77cb19d'],
     'stub': frame_time_steps, 'fps_required': True,
     'others': {
         'environment player': {'size': 564, 'fingerprints': ['2f3e3b2033be8f850185b0bfd8b52b0287ddbae5d2add960b30f239f73a96fcb']},
         'tick countdown': {'size': 196, 'fingerprints': ['9225d43238c37ece095495372d4bb8ca8750e8f795dffa5f9a4f46fcac8a1d16']},
         'tick frame time clamp': {'size': 272, 'fingerprints': ['0a98b439c178f996ad02c069c69993ca9052da172a8af570b871b929a189ae19']},
     }},
]}

# v786432 (3.0.0) main (d93b70bcb9347c11c815f29b6f18bda0): the 3D scene cameras and 2D layout viewports follow the picture's shape (Game settings > Aspect ratio / Screen shape;
# dm/host/android/xc3_wide.c). The site kind sits in the parameter's bits from 5 up:
#   0  ml::ScnRenderCam::update (main+0xfccfb4, ldr s31,[x19]): right after it computes aspect = w / h into s4 and fovy_rad = [fw::Camera + 0x1f8] * pi/180 into s6, before the
#      dirty check and projection matrix / frustum / shader-uniform build (gProj, gInvProj, gViewProj, gScreenToViewPos, gViewFovTan, culling frustum 0xfcb6c0).
#   1  Secondary render camera snapshot (main+0xfdaf18, str s0,[x0,#0x3cc]): right after it computes aspect = w / h into s8 (stored at [x0,#0x3c8]) and loads fovy_rad into s0.
#   2  ml::ScnObjCam hardcoded 16:9 aspect store (main+0x127a780, str w8,[sp,#0x28]).
#   3  ml::ScnObjCam Vert+ fovy_rad store (main+0x127a7a8, str s0,[sp,#0x24]).
#   4  ml::LayoutRenderer screen-target SetViewport sites with x19 = LayoutRenderer (main+0x1174f40, 0x117502c, 0x117523c, 0x1175468; stp s0,s1,[sp,#0x10], x0 = sp+8):
#      keeps the 1920x1080 2D UI layer centered in the middle 16:9 of the picture (both full-screen and sub-viewports), so 2D UI keeps 1:1 proportions and 3D-to-HUD markers
#      projected by the unchanged 16:9 fw::Camera align with the Hor+ / Vert+ 3D scene.
#   5  ml::LayoutRenderer screen-target SetViewport site without x19 (main+0x1174fb0; stp s0,s1,[sp,#0x10], x0 = sp+8): same centered 16:9 viewport when (s0, s1) is a 16:9 screen target.
#   6  ml::LayoutRenderer::bindTarget entry (main+0x1175060, ldr x8,[x0,#0x540]): marks this thread as binding a LayoutRenderer screen target so the SetViewport inside
#      SetRenderTargets (0xfac580..0xfac750 -> 0xfbbaa0) keeps the centered 16:9 viewport instead of resetting it to full width.
#   7  ml::LayoutRenderer::bindTarget exits (five str wzr,[x19,#0x77c] sites): clears the thread-local bindTarget flag.
#   8  SetViewport (main+0xfbbabc, ldp s0,s1,[x0]): when the thread-local bindTarget flag is set, squeezes the {x, y, w, h} viewport/scissor struct at [x0] into the middle 16:9.
#   9  ml::LayoutRenderer::bindMainTarget tail-call (main+0x1175b60, ldr x9,[x0,#0x438]): one-shot bind flag when [x0,#0x438]==0 so SetRenderTargets's SetViewport keeps the centered 16:9 viewport.
# Every original word is position independent and checked by the rewriter. The callback does nothing unless DM_VK_PICTURE_ASPECT is set to a shape other than 16:9.
_XC3_WIDE = 71   # OBS_XC3_WIDE in dm/host/dm.h
_xc3_scn = _XC3_WIDE | 0 << 13
_xc3_snap = _XC3_WIDE | 1 << 13
_xc3_obj_asp = _XC3_WIDE | 2 << 13
_xc3_obj_fov = _XC3_WIDE | 3 << 13
_xc3_ui_vp = _XC3_WIDE | 4 << 13
_xc3_ui_vp0 = _XC3_WIDE | 5 << 13
_xc3_ui_bind_in = _XC3_WIDE | 6 << 13
_xc3_ui_bind_out = _XC3_WIDE | 7 << 13
_xc3_set_vp = _XC3_WIDE | 8 << 13
_xc3_ui_bind_tail = _XC3_WIDE | 9 << 13

OBS = {
    'd93b70bcb9347c11c815f29b6f18bda0': [   # v786432 (3.0.0)
        (0xfccfb4, _xc3_scn, 'bd40027f', 'ml::ScnRenderCam::update (ldr s31,[x19]): s4 freshly computed aspect (w/h), s6 freshly computed fovy in radians'),
        (0xfdaf18, _xc3_snap, 'bd03cc00', 'secondary render camera snapshot (str s0,[x0,#0x3cc]): s8 aspect (already at [x0,#0x3c8]), s0 fovy in radians'),
        (0x127a780, _xc3_obj_asp, 'b9002be8', 'ml::ScnObjCam setup (str w8,[sp,#0x28]): w8 hardcoded 16:9 (0x3fe38e39)'),
        (0x127a7a8, _xc3_obj_fov, 'bd0027e0', 'ml::ScnObjCam setup (str s0,[sp,#0x24]): s0 fovy_rad for Vert+'),
        (0x1174f40, _xc3_ui_vp, '2d0207e0', 'ml::LayoutRenderer SetViewport #1 (stp s0,s1,[sp,#0x10]): x0=sp+8 viewport rect, x19=LayoutRenderer'),
        (0x1174fb0, _xc3_ui_vp0, '2d0207e0', 'ml::LayoutRenderer SetViewport #2 (stp s0,s1,[sp,#0x10]): x0=sp+8 viewport rect'),
        (0x117502c, _xc3_ui_vp, '2d0207e0', 'ml::LayoutRenderer SetViewport #3 (stp s0,s1,[sp,#0x10]): x0=sp+8 viewport rect, x19=LayoutRenderer'),
        (0x117523c, _xc3_ui_vp, '2d0207e0', 'ml::LayoutRenderer SetViewport #4 sub-viewport (stp s0,s1,[sp,#0x10]): x0=sp+8 viewport rect, x19=LayoutRenderer'),
        (0x1175468, _xc3_ui_vp, '2d0207e0', 'ml::LayoutRenderer SetViewport #5 (stp s0,s1,[sp,#0x10]): x0=sp+8 viewport rect, x19=LayoutRenderer'),
        (0x1175060, _xc3_ui_bind_in, 'f942a008', 'ml::LayoutRenderer::bindTarget entry (ldr x8,[x0,#0x540]): marks screen-target bind on this thread'),
        (0x117508c, _xc3_ui_bind_out, 'b9077e7f', 'ml::LayoutRenderer::bindTarget exit #1 (str wzr,[x19,#0x77c]): clears screen-target bind flag'),
        (0x11750b0, _xc3_ui_bind_out, 'b9077e7f', 'ml::LayoutRenderer::bindTarget exit #2 (str wzr,[x19,#0x77c]): clears screen-target bind flag'),
        (0x11750d4, _xc3_ui_bind_out, 'b9077e7f', 'ml::LayoutRenderer::bindTarget exit #3 (str wzr,[x19,#0x77c]): clears screen-target bind flag'),
        (0x11750e8, _xc3_ui_bind_out, 'b9077e7f', 'ml::LayoutRenderer::bindTarget exit #4 (str wzr,[x19,#0x77c]): clears screen-target bind flag'),
        (0x1175100, _xc3_ui_bind_out, 'b9077e7f', 'ml::LayoutRenderer::bindTarget exit #5 (str wzr,[x19,#0x77c]): clears screen-target bind flag'),
        (0x1175b60, _xc3_ui_bind_tail, 'f9421c09', 'ml::LayoutRenderer::bindMainTarget tail-call (ldr x9,[x0,#0x438]): one-shot screen-target bind flag when [x0,#0x438]==0'),
        (0xfbbabc, _xc3_set_vp, '2d400400', 'SetViewport (ldp s0,s1,[x0]): centers the {x,y,w,h} viewport/scissor at [x0] while inside LayoutRenderer target bind'),
    ],
}

# How general each patch is and could be (dm/tools/docs_patches.py "Binding", listed in docs/agents/game-patches.md)
BINDING = [
    {'what': 'frame-time steps below 60 fps (frame step, environment player, 30 Hz tick countdown)', 'now': 'game', 'goal': 'game', 'purpose': 'frame rate',
     'why': "the game's own fixed per-frame steps at frame rate mode 60 and its tick countdown; found by function fingerprints, each word checked",
     'checked': 'complete functions and callees, each matched once, in update v786432; the rewritten words equal those measured on one phone at 30-58 fps'},
    {'what': 'camera aspect and 2D layout viewports: 3D scene cameras follow the picture shape (Hor+ wider, Vert+ narrower) and 2D UI stays centered in the middle 16:9 (Game settings > Aspect ratio / Screen shape)',
     'now': 'build', 'goal': 'game', 'purpose': 'rendering',
     'why': 'Monolith engine ml::ScnRenderCam, ml::ScnObjCam and ml::LayoutRenderer are game-linked code at fixed offsets of this build',
     'blocked': 'one build on hand (v786432 / 3.0.0); the camera update and LayoutRenderer SetViewport sites are plain code a function fingerprint could find',
     'checked': 'v786432 by disassembly and phone runs, 2026-12-21: every original word read from main (d93b70bc); ml::ScnRenderCam::update (main+0xfccf00) recomputes aspect from viewport w/h and feeds gProj/gScreenToViewPos/culling, and ml::LayoutRenderer sets its GPU viewport and scissor through five bl #0xfbbaa0 sites'},
]
