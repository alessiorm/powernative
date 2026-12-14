# The Legend of Zelda: Ocarina of Time, Switch 2 (0400486024DEC000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies
# those of a module's NSO build ID; CUTS, OBS and MATCH_FRAME_STEP as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
CUTS = {
  # v131072 main: the movie player's video enhancement. Creating a movie player (main+0x3b5f500), the game takes the enhanced player (0x2f0 bytes, main+0x3b62cd0, then the NDVE setup
  # main+0x3b62ea0) when its NDVE manager is ready ([x0+0x460] set and its +0x10 not 0), else the plain one (0x1c0 bytes, main+0x3b619e0). The enhanced player runs an Ampere tensor network
  # (Movie/Ndve/Ndve-Nvn2-vid_seq5.dat: 14 compute dispatches a movie frame, 465 HMMA and 1,005 subgroup shuffles a thread in its largest) that took 47.5 ms of GPU time a frame on an
  # M-series Mac, against a 16.7 ms frame: the movies ran at 20 fps. A workaround for that platform limit (the HMMA chains are open in docs/reference/shaders.md, "Ampere HMMA through
  # simdgroup_matrix"): the branch always takes the plain player, which shows the decoded 1920x1080 picture as it is
  'e0f3ccfaf50065ae4ea01eb5aeb13b1a': [
    (0x3b5f524, '28010034', '09000014', 'movie player: cbz w8 → b main+0x3b5f548 (the plain player, without the NDVE tensor network)'),
  ],
}

# v131072 main: the 3D cameras and the 2D layer follow the picture's shape (Game settings > Aspect ratio; dm/host/android/oot_wide.c, GPL-3.0-or-later). Eight observation gates (five camera sites, then the HUD, movie and save picture sites; a ninth, the model LOD gate, is described at its row), each on an
# instruction that reads a sead::PerspectiveProjection's half-angle tangent (+0xac) and aspect (+0xb0) or has just written them, the gate number's upper bits naming the register that
# holds the projection. The callback rewrites the projection in place (aspect; for a narrower picture also fovy, sin, cos and tan, so the horizontal reach stays) before the read, and
# does nothing unless the launcher set DM_VK_PICTURE_ASPECT to a shape other than 16:9. Every original word is position independent and checked by the rewriter. Offsets and the
# idea: Hookshot nx2/oot_wide.py (GPL-3.0, NotRexed), after NX2navi patches-v111.txt (Ivan0xFF, MIT) and Jbuck7's GameBanana mod 737495; same game build (main e0f3ccfa...)
_OOT_WIDE = 31   # OBS_OOT_WIDE in dm/host/dm.h
_OOT_FOLIAGE = 36   # OBS_OOT_FOLIAGE in dm/host/dm.h
OBS = {
  'e0f3ccfaf50065ae4ea01eb5aeb13b1a': [
    (0x4c5340, _OOT_WIDE | 20 << 8, 'f9400108', 'camera update, after it stored the camera aspect at +0xb0 (ldr x8,[x8]); x20 the projection'),
    (0x3485cc0, _OOT_WIDE | 0 << 8, '2d558400', 'sead PerspectiveProjection matrix update (ldp s0,s1,[x0,#0xac]); x0 the projection'),
    (0x4f1e8, _OOT_WIDE | 21 << 8, '2d558ea0', 'inlined projection update (ldp s0,s3,[x21,#0xac]); x21 the projection'),
    (0x23b9a8, _OOT_WIDE | 0 << 8, '2d558c00', 'inlined projection update (ldp s0,s3,[x0,#0xac]); x0 the projection'),
    (0x33b82c, _OOT_WIDE | 2 << 8, '2d558440', 'inlined projection update (ldp s0,s1,[x2,#0xac]); x2 the projection'),
    # the 2D layer, kind in the parameter's bits from 5 up (1 HUD, 2 movie, 3 save picture): kept in the middle 16:9 of a picture of another shape
    (0x774368, _OOT_WIDE | 1 << 13, 'ad401041', 'UI canvas matrix product (ldp q1,q4,[x2], the projection rows; x0 the canvas, x2 pointed at a scaled copy for the full-screen UI projection)'),
    (0x3b5c758, _OOT_WIDE | (2 << 5 | 29) << 8, 'a941a269', 'movie layer draw, after its viewport struct at x29-0x28 is built (ldp x9,x8,[x19,#0x18]); the viewport pulled into the middle 16:9'),
    (0x284824, _OOT_WIDE | 3 << 13, 'f9400108', 'save picture: the viewport helper\'s SetViewport call (ldr x8,[x8]; x1..x4 = x, y, w, h); the middle 16:9 fills the texture'),
    # model LOD distance (kind 4; DM_OOT_LOD_SCALE): the graphics scene manager's per-frame view update, just after it stored its LOD distance offset (+0xd8c); x19 the manager
    (0x4753c8, _OOT_WIDE | (4 << 5 | 19) << 8, '38746b08', 'scene manager view update (ldrb w8,[x24,x20]); x19 the manager, whose LOD start coefficient (+0xd90) and ModelLodParam MaxLevelDistScale are scaled'),
  ] + [
    # Foliage distance (Game settings > Advanced > Foliage distance, DM_OOT_FOLIAGE_DISTANCE; dm/host/android/oot_foliage.c, MIT): the foliage system's per-frame, per-view update
    # (main+0x567c80) loads each LodSetting distance from x19, the object that holds it after its inlined getter walked the parent chain; the parameter is the field offset. The callback
    # points x19 at a thread-local copy holding the scaled value; x19 is not read again before it is written on any path after these loads
    (0x568be8, _OOT_FOLIAGE | 0x48 << 8, 'bd404a68', 'foliage update: ldr s8,[x19,#0x48] Dist_Undergrowth0'),
    (0x568c04, _OOT_FOLIAGE | 0x4c << 8, 'bd404e60', 'foliage update: ldr s0,[x19,#0x4c] Dist_Undergrowth1'),
    (0x569228, _OOT_FOLIAGE | 0x44 << 8, 'bd404668', 'foliage update: ldr s8,[x19,#0x44] Dist_Ornament'),
    (0x569244, _OOT_FOLIAGE | 0x40 << 8, 'bd404269', 'foliage update: ldr s9,[x19,#0x40] Dist_LowTreeShootLeaf'),
    (0x569260, _OOT_FOLIAGE | 0x38 << 8, 'bd403a6b', 'foliage update: ldr s11,[x19,#0x38] Dist_LowTree'),
    (0x56927c, _OOT_FOLIAGE | 0x3c << 8, 'bd403e6c', 'foliage update: ldr s12,[x19,#0x3c] Dist_LowTreeShadow'),
  ],
}

# v131072 main: the dynamic shadow's range (Game settings > Advanced > Shadow range, DM_OOT_SHADOW_RANGE; dm/host/android/oot_shadow.c). One observation gate on the cascade fit's first
# load (main+0x712f60, called only from the depth shadow's view update main+0x711464, after that frame's copy of the split distances into [x0+0x330]); x0 the depth shadow. The callback
# caps the last split and does nothing while the switch is unset
_OOT_SHADOW = 35   # OBS_OOT_SHADOW in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0x712f60, _OOT_SHADOW | 0 << 8, 'b9425008', 'depth shadow cascade fit (ldr w8,[x0,#0x250], the cascade count); x0 the depth shadow, its split distances at [x0+0x330]'))

# v131072 main: fog at the draw-distance cut (Game settings > Advanced > Fog at the cut, DM_OOT_FOG_AT_CUT; dm/host/android/oot_fog.c, MIT). Two observation gates where the graphics
# scene manager loads its main sky (+0xc98) before the two consumers of the sky's fog distances: its per-frame view update (the view's constant block) and the scene draw (the sky's
# own constants, main+0x285e20); the parameter's bits 0-4 name the register that holds the manager. The callback moves the scatter and adhoc fog's near and far in to the draw
# distance while both switches are set, and puts the game's values back otherwise
_OOT_FOG = 37   # OBS_OOT_FOG in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'] += [
    (0x4747dc, _OOT_FOG | 19 << 8, 'f9464e68', 'scene manager view update, before the fog constants (ldr x8,[x19,#0xc98], the main sky); x19 the manager'),
    (0x6428a4, _OOT_FOG | 21 << 8, 'f9464ea0', "scene draw, before the sky's constants (ldr x0,[x21,#0xc98], the main sky); x21 the manager"),
]

# v131072 main: a read-only diagnostic of the actors' area judge (DM_OOT_JUDGE_LOG; dm/host/android/oot_judge.c, MIT). One observation gate on the judge's store of an LOD component's
# area and visibility (main+0x5768, `strb w24,[x20,#0xb4]`; every path to the store passes it): x20 the component, w24 the area, w8 the visibility, w28 the squared distance's bits,
# x29 the judge's frame (its radius at x29 - 0x264). The callback only counts; nothing is written
_OOT_JUDGE = 41   # OBS_OOT_JUDGE in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0x5768, _OOT_JUDGE, '3902d298', 'actor area judge: strb w24,[x20,#0xb4] (the area; w8 the visibility, w28 the squared distance, x20 the LOD component, x29 the frame)'))

# v131072 main: post effects turned off at the source (DM_OOT_MOBILE_FX; dm/host/android/oot_mobilefx.c, MIT). One observation gate where the model scene's render pipeline
# builder (main+0xc5bd00) loads its ModelSceneConfigParam object, before it calls the feature creators; x0 the pipeline, the config at [x0+0x168]. The callback sets the masked
# create_<feature> values to 0 and does nothing while the switch is unset
_OOT_MOBILEFX = 42   # OBS_OOT_MOBILEFX in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0xc5bd24, _OOT_MOBILEFX | 0 << 8, 'f940b414', 'model scene pipeline build (ldr x20,[x0,#0x168], the scene config); x0 the pipeline'))

# v131072 main: Link's near-camera fade as a hard cut (DM_OOT_LINK_FADE; dm/host/android/oot_linkfade.c, MIT). One observation gate on the epilogue of the camera parameters'
# field visitor (main+0x2d75290, every path passes main+0x2d769c0), after the game's data has filled PlayerAlphaFadeDist* / PlayerAlphaOutDist; x20 the object. The callback
# shortens the fade ramps to 1 cm and does nothing while the switch is unset
_OOT_LINKFADE = 43   # OBS_OOT_LINKFADE in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0x2d769c0, _OOT_LINKFADE | 20 << 8, 'a9484ff4', 'camera parameters field visitor epilogue (ldp x20,x19,[sp,#0x80]); x20 the parameter object'))

# v131072 main: the volume fog off at the source (DM_OOT_MOBILE_FX bit 16; dm/host/android/oot_mobilefx.c, MIT). One observation gate on the epilogue of the environment
# palette's field visitor (main+0x3432160, every path passes main+0x3434138), after the game's data has filled VolumeFogIsEnabled (+0x24c, set flag +0x264); x20 the palette.
# The callback sets the value to 0 and the flag to 1 and does nothing while bit 16 is unset
_OOT_VOLFOG = 44   # OBS_OOT_VOLFOG in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].extend((
    (0x3434138, _OOT_VOLFOG | 20 << 8, 'a9494ff4', 'env palette field visitor epilogue (ldp x20,x19,[sp,#0x90]); x20 the palette'),
    # the Params1/Params2 visit after the game walked the parent chain (main+0x341fa60 on +0x10) to the palette whose set flag (+0x26d/+0x26f) is on: the child
    # palettes of the field hold null Params, so the density factor and the dump belong on the resolved palette (x8 / x21), 14.12.
    (0x343521c, _OOT_VOLFOG | 8 << 8, 'f9402108', 'Params1 visit, resolved palette (ldr x8,[x8,#0x40]); x8 the palette'),
    (0x3435290, _OOT_VOLFOG | 21 << 8, 'f94026a8', 'Params2 visit, resolved palette (ldr x8,[x21,#0x48]); x21 the palette'),
    # the play-time float getter (main+0x458a60): its four density loads, x22 the resolved VolumeFog object (param bit 32 = the object, not a palette; 2026-12-14)
    (0x45bcd8, _OOT_VOLFOG | (22 | 32) << 8, 'bd408ac0', 'getter MieDensity (ldr s0,[x22,#0x88]); x22 the fog object'),
    (0x45bf24, _OOT_VOLFOG | (22 | 32) << 8, 'bd408ec0', 'getter NearDensity (ldr s0,[x22,#0x8c]); x22 the fog object'),
    (0x45c2f8, _OOT_VOLFOG | (22 | 32) << 8, 'bd406ac0', 'getter FarDensity (ldr s0,[x22,#0x68]); x22 the fog object'),
    (0x45c608, _OOT_VOLFOG | (22 | 32) << 8, 'bd409ec0', 'getter RayleighDensity (ldr s0,[x22,#0x9c]); x22 the fog object')))

# v131072 main: depth of field's near layer off at run time (DM_OOT_MOBILE_FX bit 64; dm/host/android/oot_mobilefx.c, MIT). One observation gate on the scene manager's per-frame
# view update where it loads the depth of field object (main+0x478844, `ldr x8,[x22,#0x1a58]`); x22 the pipeline. The callback sets near_enable to 0 in each of the object's
# parameter sets and does nothing while bit 64 is unset
_OOT_DOFNEAR = 45   # OBS_OOT_DOFNEAR in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0x478844, _OOT_DOFNEAR | 22 << 8, 'f94d2ec8', 'scene view update loading the depth of field object (ldr x8,[x22,#0x1a58]); x22 the pipeline'))

# v131072 main: small far models cut per view (M37; DM_OOT_CULL_LOG, DM_OOT_SMALL_DIST, DM_OOT_SMALL_R; dm/host/android/oot_cull.c, MIT). gsys::ModelUnit::calcView (main+0x7bb80)
# tests each model against each view and stores its visibility word ([x23+0x10]) into the view's result (str w8,[res,#0x58]); a word without bits 0-1 is what the game itself
# stores for a model outside the frustum (main+0x7dfcc; cbz w8 right after skips the model's work in that view once the whole word is 0). The gates sit on those stores, in the three specializations PGO
# inlined (AABB and sphere each); the site (bits 8-15) tells oot_cull.c where the bounds are. Site 6 only counts the calls of the colder specializations (main+0x7c120 blr x8, one
# instruction later; a blr cannot carry a gate). All seven read only, unless DM_OOT_SMALL_DIST and DM_OOT_SMALL_R are set
_OOT_CULL = 46   # OBS_OOT_CULL in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'] += [
    (0x7de64, _OOT_CULL | 0 << 8, 'b9005b48', 'calcView specialization 1, AABB: str w8,[x26,#0x58] (w8 the visibility word; x20 the bounds, max at +0x80; x23 the view state)'),
    (0x7dfe8, _OOT_CULL | 1 << 8, 'b9005b48', 'calcView specialization 1, sphere: str w8,[x26,#0x58] (x25 the sphere: centre, radius at +0xc)'),
    (0x840d0, _OOT_CULL | 2 << 8, 'b9005b88', 'calcView specialization 2, AABB: str w8,[x28,#0x58] (bounds register not known: counted only)'),
    (0x843a8, _OOT_CULL | 3 << 8, 'b9005b88', 'calcView specialization 2, sphere: str w8,[x28,#0x58] (x22 the sphere)'),
    (0x86390, _OOT_CULL | 4 << 8, 'b9005b48', 'calcView specialization 3, AABB: str w8,[x26,#0x58] (x20 the bounds)'),
    (0x86508, _OOT_CULL | 5 << 8, 'b9005b48', 'calcView specialization 3, sphere: str w8,[x26,#0x58] (x25 the sphere)'),
    (0x7c11c, _OOT_CULL | 6 << 8, 'f90003e9', 'calcView, before a colder specialization is called (str x9,[sp]; blr x8 follows): counted only'),
]

# v131072 main: small far objects culled in the game's frustum tests (M43 "Weg B"; DM_OOT_LOD_DIST, DM_OOT_LOD_R; dm/host/android/oot_lod.c, MIT). Two leaf functions test a box
# (x1 min, x2 max) against a frustum (x0; planes (n, d) at +0x1f0, n pointing out; its own box at +0x250 / +0x25c): main+0x354d390 (6 planes, 8 callers) and main+0x354d490
# (5 planes, 36 callers, the cell cullers among them). The gate sits on the first instruction of each; the callback may point x1 and x2 at a box outside every frustum, which
# fails the test's first comparison (return 0). x1 / x2 are caller-saved and no caller reads them after the bl (all 44 checked)
_OOT_LOD = 47   # OBS_OOT_LOD in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'] += [
    (0x354d390, _OOT_LOD | 0 << 8, '91097008', 'frustum box test, 6 planes: add x8,x0,#0x25c (x0 the frustum, x1 / x2 the box min / max)'),
    (0x354d490, _OOT_LOD | 1 << 8, '91097008', 'frustum box test, 5 planes: add x8,x0,#0x25c (x0 the frustum, x1 / x2 the box min / max)'),
]

from nso_asm import ADRP, B

# The game's frame ratio. Once a frame the function at main+0x6e6be0 (v131072) divides its base rate (60.0, or 30.0 while bit 0 of [x21+0x24f] is set) by the int frame rate at
# [x21+0x2c8] (fdiv s8,s1,s0 at +0xe4) and hands the result to the time object (main+0x3b4e300: ratio at +0x10, 1 / ratio at +0x14, round(60 / ratio) at +0x1c), which the game
# steps by; the frame's own time never enters it, so a frame that takes two vsyncs at rate 60 plays at half speed. The stub gives the ratio the host's step instead: step × base / 60
# (the division's value when the host keeps frames 60 / rate vsyncs), and counts the vsyncs stepped. Until the host has decided a step, and at fps_target 0, the division runs.
# s0 and x16 / x17 are free there (s0 is written again on every path before it is read; the function uses neither x16 nor x17); s1 keeps the base rate.
# Lichii (a GPL emulator; only the fact was taken) found the division (its notes: main+0x6E6CC4, 60 / [x21+0x2C8])
def frame_step(ctx):
    here, emit, fs_site, fs_put, FS_STATE_OFF, base = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.state, ctx.base
    site = base + 0xe4
    fs_site(site, '2818201e')   # fdiv s8,s1,s0
    start = here(); emit(ADRP(16, here(), FS_STATE_OFF))
    for w in (0xb9400211,   # ldr w17,[x16]          target fps (0 = off)
              0x340001b1,   # cbz w17,orig (+13)
              0xb9402211,   # ldr w17,[x16,#0x20]    step in vsyncs
              0x34000171,   # cbz w17,orig (+11)     not decided yet
              0x1e230220,   # ucvtf s0,w17
              0xf9401a10,   # ldr x16,[x16,#0x30]
              0x8b110210):  # add x16,x16,x17
        emit(w)
    emit(ADRP(17, here(), FS_STATE_OFF))
    for w in (0xf9001a30,   # str x16,[x17,#0x30]    vsyncs stepped
              0x1e210808,   # fmul s8,s0,s1          step × base rate
              0x52a84e10,   # mov w16,#0x42700000    60.0
              0x1e270200,   # fmov s0,w16
              0x1e201908):  # fdiv s8,s8,s0          / 60
        emit(w)
    emit(B(here(), site + 4))
    emit(0x1e201828); emit(B(here(), site + 4))   # orig: fdiv s8,s1,s0; back
    # Lichii's add-ons (upstream's opt-in options) at their v131072 offsets: that build only (the docs' dry run, build_id None, lists this function's own sites)
    unlock = lichii_options(ctx, site, start) if getattr(ctx, 'build_id', None) == 'e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348000000000000000000000000' else None
    fs_put(site, [B(site, unlock or start)], "frame ratio: the host's step × base rate / 60 instead of base rate / the game's frame rate (state page target fps; 0 = the game's ratio)"
           + ('; FPS Unlock (state +0x38 bit 2) first: the step from the guest clock' if unlock else ''))
    dynamic_resolution(ctx)

# The game's dynamic resolution (game__gfx__DynamicResolutionParam: LoadThreshold, ReduceCounterMax, IncreaseCounterMax and a list of levels, each a ResolutionReduceScale and a
# Priority). Its controller's update (main+0x805aa0, v131072) reads the frame's GPU time, subtracts what its cost model predicts at the current size and keeps the residual's trend;
# the level function (main+0x8065e0) adds that residual to the model's cost at each level and returns the best level that stays under the threshold, 0 (the full size, 1536x864)
# when the current size does; the update moves to a lower level after ReduceCounterMax frames that ask for it and back up after IncreaseCounterMax. Its scale divides the 3D views.
# On the Mac the GPU holds 1536x864 within a 60 fps frame, yet the controller sat at 683x384 for minutes after a loading screen (game note, Dynamic resolution). With
# DM_DYNAMIC_RESOLUTION 0 (the default; state +0x40 0) the stub makes the level function return 0, so the update climbs to full resolution and stays; 1 runs the game's function.
# The function is a leaf: x16 / x17 are free at its entry, and w0 is its only result (the original also stores the predicted cost at +0x18, which only this function and the update's
# own decision read)
def dynamic_resolution(ctx):
    here, emit, fs_site, fs_put, FS_STATE_OFF = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.state
    site = ctx.others.get('dynamic resolution')
    if site is None: return   # not found in this build (a red line from the locator): the game's own dynamic resolution
    fs_site(site, '017c40bd')   # ldr s1,[x0,#0x7c]
    # State +0x40: 0 level 0, 1 the game's choice, 2 + k the palette's level k (DM_OOT_DRS_LEVEL, live: oot_drs.c writes it; the host keeps k at 0..9)
    start = here(); emit(ADRP(16, here(), FS_STATE_OFF))
    for w in (0xb9404210,   # ldr w16,[x16,#0x40]    dynamic resolution field
              0x340000b0,   # cbz w16,zero (+5)
              0x71000a10,   # subs w16,w16,#2
              0x540000a3,   # b.lo orig (+5)         1: the game's choice
              0x2a1003e0,   # mov w0,w16             2 + k: level k
              0xd65f03c0,   # ret
              0x2a1f03e0,   # zero: mov w0,wzr       level 0: full resolution
              0xd65f03c0,   # ret
              0xbd407c01):  # orig: ldr s1,[x0,#0x7c]
        emit(w)
    emit(B(here(), site + 4))
    fs_put(site, [B(site, start)], 'dynamic resolution level: 0 (full resolution), the game\'s choice when state +0x40 is 1 (DM_DYNAMIC_RESOLUTION), level k when it is 2 + k (DM_OOT_DRS_LEVEL)')
    ctx.capabilities.add('DYNAMIC_RESOLUTION')

def lichii_options(ctx, game_step, ratio_stub):
    """Native equivalents of Lichii's resolution, texture pool and frame timing add-ons. → the FPS Unlock stub's start, which frame_step puts at game_step (its own
    frame-ratio site): with the flag clear it goes on to ratio_stub, frame_step's host-step ratio, instead of the original division"""
    here, emit, site, put, state = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.state

    resolution, full_scale = 0x805bd0, 0x80640c
    site(resolution, 'e8410036')             # tbz w8,#0,full_scale
    start = here()
    emit(0xa9bf47f0)                       # stp x16,x17,[sp,#-16]!
    emit(ADRP(16, here(), state))
    emit(0xb9403a10)                       # ldr w16,[x16,#0x38]
    emit(0x37000090)                       # tbnz w16,#0,full
    emit(0x36000068)                       # tbz w8,#0,full (original condition)
    emit(0xa8c147f0)                       # ldp x16,x17,[sp],#16
    emit(B(here(), resolution + 4))
    emit(0xa8c147f0)                       # full: ldp x16,x17,[sp],#16
    emit(B(here(), full_scale))
    put(resolution, [B(resolution, start)], 'Max Resolution: optional full-scale branch of the dynamic resolution controller')

    texture_pool = 0xc2a36c
    site(texture_pool, 'e82701a9')           # stp x8,x9,[sp,#0x10]
    start = here()
    emit(0xa9bf47f0)                       # stp x16,x17,[sp,#-16]!
    emit(ADRP(16, here(), state))
    emit(0xb9403a10)                       # ldr w16,[x16,#0x38]
    emit(0x36080050)                       # tbz w16,#1,store
    emit(0xd37ff908)                       # lsl x8,x8,#1
    emit(0xa8c147f0)                       # store: ldp x16,x17,[sp],#16
    emit(0xa90127e8)                       # stp x8,x9,[sp,#0x10] (original store)
    emit(B(here(), texture_pool + 4))
    put(texture_pool, [B(texture_pool, start)], 'Texture Pool x2: optional doubling of the initial graphics allocation')

    # This update adds s8 to the game's accumulator. The original divides a 30 or 60 Hz
    # reference (s1) by the integer frame-rate field; the alternative multiplies it by
    # elapsed guest seconds. Presentation is still governed by the separate frame controller.
    # PowerVR line: the same site as frame_step's frame ratio (main+0x6e6cc4), so frame_step asserts and puts it; the previous sample is at state +0x58
    # (+0x40 is DM_DYNAMIC_RESOLUTION's, +0x48..+0x57 the screen shape's)
    start = here()
    emit(0x1e201828)                       # fdiv s8,s1,s0 (also the first sample's fallback)
    emit(0xa9bd2fea)                       # stp x10,x11,[sp,#-48]!
    emit(ADRP(10, here(), state))
    emit(0xb940394a)                       # ldr w10,[x10,#0x38]
    emit(0x3710006a)                       # tbnz w10,#2,measure
    emit(0xa8c32fea)                       # ldp x10,x11,[sp],#48
    emit(B(here(), ratio_stub))            # flag clear: frame_step's host-step ratio
    emit(0xf9000bec)                       # measure: str x12,[sp,#16]
    emit(0x3d800bf0)                       # str q16,[sp,#32]
    ctx.counter(10, game_step)             # x10 = the host's 31.25 MHz Switch 2 clock
    emit(ADRP(11, here(), state))
    for word in (
        0xf9402d6c,                       # ldr x12,[x11,#0x58] (previous sample)
        0xf9002d6a,                       # str x10,[x11,#0x58]
        0xb40001cc,                       # cbz x12,restore
        0xcb0c014a,                       # sub x10,x10,x12
        0x9e220148,                       # scvtf s8,x10
        0x528e0beb,                       # movz w11,#0x705f
        0x72a6612b,                       # movk w11,#0x3309,lsl #16
        0x1e270170,                       # fmov s16,w11 (1 / 31,250,000)
        0x1e300908,                       # fmul s8,s8,s16
        0x1e2703f0,                       # fmov s16,wzr
        0x1e306908,                       # fmaxnm s8,s8,s16
        0x529999ab,                       # movz w11,#0xcccd
        0x72a7b98b,                       # movk w11,#0x3dcc,lsl #16
        0x1e270170,                       # fmov s16,w11 (0.1 s; cap after a stall)
        0x1e307908,                       # fminnm s8,s8,s16
        0x1e210908,                       # fmul s8,s8,s1
        0x3dc00bf0,                       # restore: ldr q16,[sp,#32]
        0xf9400bec,                       # ldr x12,[sp,#16]
        0xa8c32fea,                       # ldp x10,x11,[sp],#48
    ):
        emit(word)
    emit(B(here(), game_step + 4))
    ctx.oot_patches = 1
    return start

MATCH_FRAME_STEP = {'main': [
    {'name': 'frame ratio from the host\'s step', 'size': 0x9b4, 'fingerprints': ['6ae2aff5344d14568e4dbaf93455e2d8278384bf892ed6c6eca87fef98fbcd1d'], 'stub': frame_step,   # v131072 main+0x6e6be0
     'others': {'dynamic resolution': {'size': 0x294, 'fingerprints': ['7af6ceb0aedf8e0c17dc08ce17fcd6a7cba6d394a0d09e3b504c6d668dc418e7']}}},   # v131072 main+0x8065e0
]}

BINDING = [
    {'what': 'frame ratio from the host\'s step', 'now': 'game', 'goal': 'game', 'purpose': 'frame rate',
     'why': "the game's own frame-ratio division, found by its function's fingerprint on any build that keeps the function",
     'checked': 'v131072 main: one function with this fingerprint, the site and its free registers read by disassembly (2026-11-08)'},
    {'what': 'dynamic resolution held at full size', 'now': 'game', 'goal': 'game', 'purpose': 'rendering',
     'why': "the game's own dynamic-resolution level function, found by its function's fingerprint on any build that keeps the function; switchable (DM_DYNAMIC_RESOLUTION)",
     'checked': 'v131072 main: one function with this fingerprint (a leaf, x16 / x17 free), its callers and the controller read by disassembly (2026-11-08)'},
    {'what': 'camera aspect: the 3D cameras follow the picture shape (Game settings > Aspect ratio)', 'now': 'build', 'goal': 'game', 'purpose': 'rendering',
     'why': 'sead::PerspectiveProjection is the same in every title of this engine, but the five read sites are fixed addresses of this build',
     'blocked': 'one build on hand; the projection reads are plain sead code and could be found by function fingerprint'},
    {'what': 'draw distance: the main camera\'s far plane capped (Game settings > Advanced > Draw distance, DM_OOT_DRAW_DISTANCE)', 'now': 'build', 'goal': 'game', 'purpose': 'frame rate',
     'why': 'a per-game rule because no general one can do it: the game decides what to draw and clips by its own camera, so the host sees only draw calls; it rides the camera aspect gates (same sites, same 16:9 test)',
     'blocked': 'the projection reads are plain sead code and could be found by function fingerprint; fog or LOD-distance parameters (RomFS) are the other levers, see the game note'},
    {'what': 'model LOD distance: LodStartDistCoef and MaxLevelDistScale scaled (Game settings > Advanced > Model detail distance, DM_OOT_LOD_SCALE)', 'now': 'build', 'goal': 'game', 'purpose': 'frame rate',
     'why': 'a per-game rule because no general one can do it: the game picks each model\'s LOD level from its own distance and parameters, the host sees only draw calls; one gate on the scene manager\'s per-frame view update writes the two shared inputs',
     'blocked': 'one build on hand; the gate and the manager offsets are this build\'s, the LOD function could be found by fingerprint (its ModelLodParam handle +0xd50)'},
    {'what': 'shadow range: the dynamic shadow\'s last cascade split capped (Game settings > Advanced > Shadow range, DM_OOT_SHADOW_RANGE)', 'now': 'build', 'goal': 'game', 'purpose': 'frame rate',
     'why': 'a per-game rule because no general one can do it: the host sees the depth passes\' draws, not the slices the game fits its cascades to; the split array is agl\'s, the gate a fixed address of this build',
     'blocked': 'one build on hand; the cascade fit is plain agl code and could be found by function fingerprint'},
    {'what': 'foliage distance: the foliage LodSetting draw distances scaled (Game settings > Advanced > Foliage distance, DM_OOT_FOLIAGE_DISTANCE)', 'now': 'build', 'goal': 'game', 'purpose': 'frame rate',
     'why': "a per-game rule because no general one can do it: the distances are the game's own foliage data, read by its foliage update at six fixed loads of this build; the RomFS files are not changed",
     'blocked': 'one build on hand; the six loads sit in the foliage update, which a function fingerprint could find'},
    {'what': 'fog at the cut: the sky\'s scatter and adhoc fog distances pulled in to the draw distance (Game settings > Advanced > Fog at the cut, DM_OOT_FOG_AT_CUT)', 'now': 'build', 'goal': 'game', 'purpose': 'rendering',
     'why': "a per-game rule because no general one can do it: the fog distances are four floats of agl's sky that the game turns into constant-buffer terms each frame; the host cannot tell them apart in the buffers, and the two gates are fixed addresses of this build",
     'blocked': 'one build on hand; the sky layout is agl\'s and the two loads sit in the scene manager\'s view update and scene draw, which a function fingerprint could find'},
    {'what': 'Max Resolution: optional full-scale dynamic resolution path', 'now': 'build', 'goal': 'game', 'purpose': 'rendering',
     'why': 'the title has its own dynamic resolution controller and full-scale branch', 'blocked': 'one full build ID and branch verified'},
    {'what': 'Texture Pool x2: optional larger initial graphics allocation', 'now': 'build', 'goal': 'game', 'purpose': 'memory',
     'why': 'the allocator is in the game and full-scale rendering can exhaust the original pool', 'blocked': 'one full build ID and allocator call verified'},
    {'what': 'FPS Unlock: optional elapsed-time update step', 'now': 'build', 'goal': 'game', 'purpose': 'frame rate',
     'why': 'the game update derives a fractional step from its integer frame rate', 'blocked': 'one full build ID and update hook verified'},
]

# v131072 main: the light pre-pass at half size by the game's own switch (DM_OOT_LIGHT_HALF; dm/host/android/oot_lighthalf.c, MIT). One observation gate in the model
# scene pipeline build (main+0xc5bd00) after it loads the run-time scene config (x20); the callback sets light_prepass_texture_half (+0x1768). Found with REA/Ghidra 2026-12-04
_OOT_LIGHTHALF = 48   # OBS_OOT_LIGHTHALF in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0xc5bd2c, _OOT_LIGHTHALF | 20 << 8, 'aa0203fa', 'model scene pipeline build (mov x26,x2), after ldr x20,[x0,#0x168]; x20 the run-time scene config'))

# v131072 main: water at half resolution by the game's own switch, with a one-line dump of the scene config's create_/water/reduced values (DM_OOT_WATER_HALF;
# dm/host/android/oot_water.c, MIT), and the dynamic shadow maps' size (DM_OOT_SHADOW_SIZE, also DM_OOT_SHADOW_CASCADES and DM_OOT_CUBE_SIZE of the effect pack DM_FX_PAKET;
# dm/host/android/oot_shadowsize.c, MIT). Gates in the model scene pipeline
# build (main+0xc5bd00) after ldr x20,[x0,#0x168]; x20 the run-time scene config. REA/Ghidra 2026-12-04 (bcdec/REA-WASSER-POSTFX-2026-12-04.md, REA-SCHATTEN-2026-12-04.md)
_OOT_WATER = 49        # OBS_OOT_WATER in dm/host/dm.h
_OOT_SHADOWSIZE = 50   # OBS_OOT_SHADOWSIZE in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].extend([
    (0xc5bd30, _OOT_SHADOWSIZE | 20 << 8, 'aa0103f9', 'model scene pipeline build (mov x25,x1), after ldr x20,[x0,#0x168]; x20 the run-time scene config'),
    (0xc5bd38, _OOT_WATER | 20 << 8, 'aa0003f3', 'model scene pipeline build (mov x19,x0), after ldr x20,[x0,#0x168]; x20 the run-time scene config')])

# v131072 main: the grass cost by the game's own foliage parameters (DM_OOT_TURF_DENSITY, DM_OOT_TURF_MIN_BLADES, DM_OOT_HANDHELD_AGGRESSIVE, DM_OOT_TURF_POLYLEN;
# dm/host/android/oot_turf.c, MIT). Gates on the field visitors' every-exit epilogue (csinc w21,wzr,wzr,ne), x20 the object (mov x20,x0 at main+0x2be9220 / 0x2bed330).
# REA/Ghidra 2026-12-04 (bcdec/REA-LAUB-2026-12-04.md, REA-SCHATTEN-2026-12-04.md section 4)
_OOT_TURF = 51      # OBS_OOT_TURF in dm/host/dm.h
_OOT_TURFLOD = 52   # OBS_OOT_TURFLOD in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].extend([
    (0x2be9d7c, _OOT_TURF | 20 << 8, '1a9f17f5', 'ResFoliageScene field visitor epilogue (csinc w21,wzr,wzr,ne); x20 the object'),
    (0x2bed694, _OOT_TURFLOD | 20 << 8, '1a9f17f5', 'ResLodSetting field visitor epilogue (csinc w21,wzr,wzr,ne); x20 the object')])

# v131072 main: the environment cube map's capture pace by the game's own mode byte (DM_OOT_CUBE_FACES; dm/host/android/oot_cubetakt.c, MIT). One observation gate in the
# cube map manager's per-frame plan (main+0x33d6a0) before it reads the faces a frame (ldrb w9,[x19,#0xb] at main+0x33d734); x19 the manager. REA/Ghidra 2026-12-05
_OOT_CUBETAKT = 53   # OBS_OOT_CUBETAKT in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0x33d730, _OOT_CUBETAKT | 19 << 8, 'b9426a6a', 'cube map plan (ldr w10,[x19,#0x268]), before ldrb w9,[x19,#0xb]; x19 the cube map manager'))

# v131072 main: the 2D fluid simulation (AglShader eularian_fluid_simulation, three compute steps a frame) every n-th frame with n times the time step, by the game's own
# "not enabled" return of the simulator's update (DM_OOT_FLUID_EVERY; dm/host/android/oot_fluid.c, MIT). Site 0 the update's first instruction (x0 the simulator, x2 the
# view), sites 1 and 2 its loads of the frame's time step and noise phase step (x24 the base, overwritten by the game before its next read). REA/Ghidra 2026-12-07
_OOT_FLUID = 54   # OBS_OOT_FLUID in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].extend([
    (0x46b8a0, _OOT_FLUID | 0 << 8, '3940c008', 'fluid simulator update, entry (ldrb w8,[x0,#0x30], the enable byte; cmp w8,#1; b.ne ret follow); x0 the simulator'),
    (0x46bad8, _OOT_FLUID | 1 << 8, 'bd400309', 'fluid simulator update (ldr s9,[x24]), the frame time step'),
    (0x46bba4, _OOT_FLUID | 2 << 8, 'bd400b01', 'fluid simulator update (ldr s1,[x24,#0x8]), the noise phase step')])

# v131072 main: no neighbouring map preloaded during play (DM_OOT_OCB_PRELOAD=0; dm/host/android/oot_ocb.c, MIT, after Longshot 0bf5fbef0). The preload manager's
# update main+0x3299880 tests its choice w21 at +0x548 (tbnz, PC-relative): the gate is the fcmp at +0x520, after the csel that sets w21, on every way to +0x548
_OOT_OCB = 55   # OBS_OOT_OCB in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0x3299da0, _OOT_OCB, '1e202020', 'neighbouring map preload update (fcmp s1,s0), after csel w21 (the unit); x19 the manager'))

# v131072 main: two NVN memory pools the game never maps made CPU_NO_ACCESS (DM_OOT_POOL_NOCPU=1; dm/host/android/oot_pool.c, MIT, after Longshot 19f9da05e). The game's
# `mov w1,#0x22` (descriptor pool, main+0x946570) and `mov w1,#0x12` (event pool, main+0xf4928c) set the flags, so each gate is the next instruction, before the blr
# to nvnMemoryPoolBuilderSetFlags; nothing branches to either
_OOT_POOL = 56   # OBS_OOT_POOL in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].extend([
    (0x946574, _OOT_POOL | 0 << 8, 'f947f908', 'descriptor pool creator (ldr x8,[x8,#0xff0], the SetFlags pointer), after mov w1,#0x22; w1 the flags'),
    (0xf49290, _OOT_POOL | 1 << 8, 'f947f908', 'event pool creator (ldr x8,[x8,#0xff0], the SetFlags pointer), after mov w1,#0x12; w1 the flags')])

# v131072 main: every model's LOD level n steps coarser, also right at the camera (DM_OOT_LOD_BIAS=<1..4>, DM_OOT_LOD_BIAS_LOG; dm/host/android/oot_lodbias.c, MIT).
# gsys::ModelUnit::calcView's three inlined specializations end their LOD choice alike: cmp w8,w22; csel w8,w8,w22,gt (the model's own lowest level); and w9,w8,#0xff;
# strb w8,[x21]. The gate is the `and`, so the store and the shadow test against [x29-0xc0]+0x4c both see the new level; the level count is [x29-0x94]. Nothing branches
# to the three (scan main+0x7bb80..0x88800), no x18, not PC-relative. REA 07.12., bcdec/OCARINA-GEOMETRIE-2026-12-07.md
_OOT_LODBIAS = 57   # OBS_OOT_LODBIAS in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].extend([
    (0x7e2bc, _OOT_LODBIAS | 0 << 8, '12001d09', 'calcView specialization 1, LOD level (and w9,w8,#0xff before strb w8,[x21]); x29 the frame: level count at -0x94, result at -0xc0'),
    (0x84fe0, _OOT_LODBIAS | 1 << 8, '12001d09', 'calcView specialization 2, LOD level (and w9,w8,#0xff before strb w8,[x21])'),
    (0x867dc, _OOT_LODBIAS | 2 << 8, '12001d09', 'calcView specialization 3, LOD level (and w9,w8,#0xff before strb w8,[x21])')])
# calcView's non-inlined specializations (every flag combination but the three inlined ones, e.g. occlusion query options off) pick the level in main+0x36982e0;
# 0x3698370 is its `and w9,w10,#0xff` before `strb w10,[x8]`, no branch targets it (whole binary). REA 14.12. (bcdec/OCC-OFF-GEOMETRIE-1214.md)
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0x3698370, _OOT_LODBIAS | 3 << 8, '12001d49', 'calcView out-of-line LOD pick main+0x36982e0 (and w9,w10,#0xff before strb w10,[x8]); w10 the level, [x1] the result, [x1+0x2c] the level count'))

# v131072 main: the game's own forced LOD level per model (DM_OOT_LOD_FORCE=<count>:<S>:<level>, DM_OOT_LOD_LOG; dm/host/android/oot_lodforce.c, MIT).
# calcView's three specializations read the model's LOD info +0x84 (signed, -1 = none) as `ldrsb w9,[xN,#0x84]; cmn w9,#1; b.ne` (main+0x7e1c8/x25, 0x84584/x24,
# 0x866e8/x25); not -1 goes to min(w9, count - 1) (main+0x7f71c). The gate is the `cmn`, so a w9 set there takes that path. Nothing branches to the three
# (scan main+0x7bb80..0x88800), not PC-relative, not in main.obs/gates/sites/cuts.tsv. REA 12.12., bcdec/MATERIAL-9MS-2026-12-12.md
_OOT_LODFORCE = 65   # OBS_OOT_LODFORCE in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].extend([
    (0x7e1cc, _OOT_LODFORCE | (25 | 0 << 5) << 8, '3100053f', 'calcView specialization 1, forced LOD level (cmn w9,#1 after ldrsb w9,[x25,#0x84]); x25 the LOD info'),
    (0x84588, _OOT_LODFORCE | (24 | 1 << 5) << 8, '3100053f', 'calcView specialization 2, forced LOD level (cmn w9,#1 after ldrsb w9,[x24,#0x84]); x24 the LOD info'),
    (0x866ec, _OOT_LODFORCE | (25 | 2 << 5) << 8, '3100053f', 'calcView specialization 3, forced LOD level (cmn w9,#1 after ldrsb w9,[x25,#0x84]); x25 the LOD info')])

# v131072 main: no occlusion queries by the game's own options (DM_OOT_OCC_OFF=1; dm/host/android/oot_occoff.c, MIT). main+0x11ac790 copies the scene parameters into its
# options; create_z_pre_pass_occlusion_query and create_samples_passed_query are each read with ldrb w8,[x0] at three places (first write, update compare, update store).
# Gates on the next instruction set w8 to 0. Sites from cLohan's community "Occlusion Off" (zortos293/Lichii#641); words checked 2026-12-08 (bcdec/VERDECKUNG-ANALYSE-2026-12-08.md)
_OOT_OCCOFF = 58   # OBS_OOT_OCCOFF in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].extend([
    (0x11ace6c, _OOT_OCCOFF | 0 << 8, '390062c8', 'option copy, z-prepass occlusion query first write (strb w8,[x22,#0x18]) after ldrb w8,[x0]'),
    (0x11b8290, _OOT_OCCOFF | 1 << 8, '394062c9', 'option copy, z-prepass occlusion query update compare (ldrb w9,[x22,#0x18]) after ldrb w8,[x0]'),
    (0x11b82a8, _OOT_OCCOFF | 2 << 8, 'aa1603e0', 'option copy, z-prepass occlusion query update store (mov x0,x22) after ldrb w8,[x0]'),
    (0x11acecc, _OOT_OCCOFF | 3 << 8, '390062c8', 'option copy, samples-passed query first write (strb w8,[x22,#0x18]) after ldrb w8,[x0]'),
    (0x11b82e0, _OOT_OCCOFF | 4 << 8, '394062c9', 'option copy, samples-passed query update compare (ldrb w9,[x22,#0x18]) after ldrb w8,[x0]'),
    (0x11b82f8, _OOT_OCCOFF | 5 << 8, 'aa1603e0', 'option copy, samples-passed query update store (mov x0,x22) after ldrb w8,[x0]')])

# v131072 main: the game's precomputed culling counted (DM_OOT_PVS_LOG; dm/host/android/oot_pvs.c, MIT). IsCulled main+0xbb740 (mgr, banc hash) returns 1 for an actor in
# the list of every active cell; the gate on its epilogue reads w0 and the manager in x19, and changes nothing. No branch targets main+0xbb7f0 (whole binary, imm26/19/14);
# main+0xbb7ec before it is a target and is not used. REA 14.12. (bcdec/PRECOMPUTED-CULLING-1214.md)
_OOT_PVS = 66   # OBS_OOT_PVS in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0xbb7f0, _OOT_PVS | 0 << 8, 'a9424ff4', 'IsCulled epilogue (ldp x20,x19,[sp,#0x20]); w0 1 = culled, x19 the PreComputedCulling manager'))
# slot 9 tests Land_* scenery against the cell lists itself; main+0x34e9fc is past the manager's 0x1003 check and before bit 6, no branch targets it (bcdec/PVS-FELD-1214.md 6)
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0x34e9fc, _OOT_PVS | 1 << 8, 'f9404676', 'slot 9 PreComputedCulling test (ldr x22,[x19,#0x88]); x21 the manager, x19 the pre-actor entry'))

# v131072 main: the dynamic resolution's GPU budget (DM_OOT_DRS_BUDGET_MS=<ms>; dm/host/android/oot_drs.c, MIT). The GPU load profiler (main+0x5a8f0) divides the frame's
# GPU time by a 60 Hz frame, 16666.666 us at main+0x3e40ec8, loaded only here; x8 is the adrp page and is written again at main+0x5aa64 before any read. The callback
# points x8 at a host float with the budget; nothing branches to the site. REA 08.12. (bcdec/REA-RENDERPIPELINE-SWITCH2-2026-12-08.md 1.3, bcdec/DRS-PORT-2026-12-08.md)
_OOT_DRS = 59   # OBS_OOT_DRS in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0x5aa54, _OOT_DRS | 8 << 8, 'bd4ec902', 'GPU load profiler, the 60 Hz budget (ldr s2,[x8,#0xec8]); x8 the page, x21 / x22 the two reports in ns'))

# v131072 main: the engine's far actors (HLOD) counted and the near actors' display radius scaled (DM_OOT_FAR_LOG=1, DM_OOT_NEAR_RADIUS=<0.2..1>; dm/host/android/oot_far.c, MIT).
# The create checks main+0x9cd80 / main+0x1aaba0 (GameActorInfo.DisplayRadius) and the delete check main+0x9f7e0 (DisplayRadius + DeleteRadiusOffset) scale the radius by the
# placement (main+0x34d9b0, w0 back); each gate is the first instruction after that call, the entry register in the parameter bits 0-4. Nothing branches to the three sites.
# The scale only acts once a far actor (flags bit 17, GameActorInfo IsFarActor) was checked. REA 08.12. (bcdec/REA-FERNAKTEURE-2026-12-08.md)
_OOT_FAR = 60   # OBS_OOT_FAR in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].extend([
    (0x9ceec, _OOT_FAR | 22 << 8, '1e270000', 'actor create check A, after the placement scale (fmov s0,w0; w0 the display radius); x22 the entry'),
    (0x1aac48, _OOT_FAR | 21 << 8, '79413aa8', 'actor create check B, after the placement scale (ldrh w8,[x21,#0x9c]; w0 the display radius); x21 the entry'),
    (0x9fa90, _OOT_FAR | 21 << 8, '79413ab9', 'actor delete check, after the placement scale (ldrh w25,[x21,#0x9c]; w0 display radius + DeleteRadiusOffset); x21 the entry')])

# v131072 main: LIFE_CAP, a shorter life radius for small static scenery (DM_OOT_LIFE_CAP=<m>, live; dm/host/android/oot_life.c, MIT). All 15 placement radius checks (create,
# delete, load, unload) take their RSDB/ActorInfo radius through main+0x34d9b0 (scaled by the placement); its one exit main+0x34da04 holds it in w8, x2 the entry, x30 the caller.
# main+0x34d9b0 is a leaf, nothing branches to 0x34da04. REA 08.12. (bcdec/REA-LIFECONDITION-2026-12-08.md)
_OOT_LIFE = 61   # OBS_OOT_LIFE in dm/host/dm.h
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].append(
    (0x34da04, _OOT_LIFE, 'aa008100', 'placement radius exit of main+0x34d9b0 (orr x0,x8,x0,lsl #32; w8 the scaled radius, x2 the entry, the guest x30 the caller)'))
# The far display test of UsePreActorRenderer scenery is the checker's slot 9 main+0x34e940: it scales DisplayRadius inline, without main+0x34d9b0 (bcdec/LIFE-CAPPED0-2026-12-09.md).
# main+0x34ec18 is no branch target (whole-binary scan); every path to it has x19 the entry, x22 its parameters.
OBS['e0f3ccfaf50065ae4ea01eb5aeb13b1a'].extend([
    (0x34ec18, _OOT_LIFE | 1 << 8, '1e270100', 'pre-actor display test in main+0x34e940 (fmov s0,w8; w8 the unscaled DisplayRadius, x8 high word its distance type, x19 the entry)'),
    (0x34eab8, _OOT_LIFE | 2 << 8, 'a9444ff4', "slot 9's epilogue in main+0x34e940 (ldp x20,x19,[sp,#0x40]; w0 1 = displayed, x19 the entry): the impostor rings hide here (oot_ring.h)")])
