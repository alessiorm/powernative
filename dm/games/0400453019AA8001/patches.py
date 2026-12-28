# Xenoblade Chronicles X: Definitive Edition - Nintendo Switch 2 Edition (0400453019AA8001): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads
# every profile's patches.py and applies those of a module's NSO build ID; CUTS, OBS and FRAME_STEP as described there ("Registered patches")

_FPS_VMODE_IV, _FPS_VMODE_MODE = 63, 64   # OBS_FPS_VMODE_IV and OBS_FPS_VMODE_MODE in dm/host/dm.h: both setters need a gate

OBS = {
    'cecd404955035a51747c746cfa652e10': [   # 2.0.0, main
        # The frame interval's setter (main+0xa991f8, a leaf): it keeps the old interval at [[main+0x1e37db8]] and stores the new one, w0, through the slot main+0x1e37da8, the only
        # store through that slot in main. Six calls: 1 in play (main+0x322920, +0x32faf8), 2 where the game runs at 30 (main+0x324f08, +0x324f48, +0x325200, +0xad2ef8; the last
        # sets the interval alone). The gate on its store tells the host each interval the game asks for (hle_fpslock.c vmode_gate), so a frame rate cap lifted gives back the
        # game's own (the profile's fps_vmode row)
        (0xa9920c, _FPS_VMODE_IV, 'b9000100', "the frame interval's store (str w0,[x8]): the interval in w0"),
        # The 60 fps mode's setter (main+0xa98a6c, a leaf): w0 & 1 into w9, stored at +0x301 of the object at [main+0x1ec9018] when that exists (the only store through that global
        # at +0x301). Five calls, each after the interval's: on in play, off where the game runs at 30. 32 readers turn it into 0.5 or 1.0 (60.0 or 30.0) through the getter
        # main+0xa98a88
        (0xa98a80, _FPS_VMODE_MODE | 9 << 8, '390c0509', "the 60 fps mode's store (strb w9,[x8,#0x301]): the bit in w9"),
    ],
}

# How general each patch is and could be (dm/tools/docs_patches.py "Binding", listed in docs/agents/game-patches.md)
BINDING = [
    {'what': "the frame interval's setter: the interval the game asks for, for the frame rate cap", 'now': 'build', 'goal': 'game', 'purpose': 'frame rate',
     'why': "a short leaf function of this game's own code at a fixed offset per main build; a function match could find it in another build of the game", 'blocked': 'one build on hand'},
    {'what': "the 60 fps mode's setter: the mode the game asks for, for the frame rate cap", 'now': 'build', 'goal': 'game', 'purpose': 'frame rate',
     'why': "a short leaf function of this game's own code at a fixed offset per main build; a function match could find it in another build of the game", 'blocked': 'one build on hand'},
]
