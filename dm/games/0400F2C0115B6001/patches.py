# The Legend of Zelda: Tears of the Kingdom – Nintendo Switch 2 Edition (0400F2C0115B6001): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's
# patches.py and applies those of a module's NSO build ID; CUTS as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
import totk_screen_pick

CUTS = {
  # 1.4.3 main: the prerendered movies' neural upscaler. After opening a movie the player (main+0x2c242e4) has its VideoRenderer make a MovieRenderer (main+0x2c26a8c: a 45 MB RouleauHeap,
  # then main+0x29642c8, which loads roulibr_nvn.dat and rouleau.ndsr) into +0x1a0 and sets the flag at +0x1a8. The renderer's draw (main+0x2c26b30) runs the networks when both are
  # set (main+0x2c26cd0..0x2c26cf4 → main+0x2964e48), else it draws the decoded Y and UV planes with an agl shader that converts them to RGB (main+0x2c26cfc → main+0x28efd84).
  # On an Adreno 840 every movie frame then held the GPU for 323 ms (a 1920x1080 movie at 30 fps, whose decoding took 5 ms): 3 pictures a second, and the phone's own screens slow with
  # them. A workaround for that platform limit, as Ocarina of Time's movie player (0400486024DEC000): the networks are written for the Switch 2's tensor instructions, which the
  # translator spells out (docs/reference/movies.md, "A game's neural movie upscaler holds the GPU for longer than a movie frame"). The renderer is never made: both fields keep the constructor's 0 (main+0x2c26720), which
  # the draw and the teardown (main+0x2c26ea8) test, and the caller does not read the result. The CPU boost the function asks for is dropped with it, as is the teardown's release of it
  '6fc84352f8ff29908d3e708f11be183a': [
    (0x2c26a8c, '7f2303d5', 'c0035fd6', 'movie renderer: pacibsp → ret (the neural upscaler is not made; the game draws the decoded picture itself)'),
  ],
}

# The Ultrahand / Recall screen-pick use-after-free, as in the Switch version's profile (0100F2C0115B6000): this main has the same seven sites, in functions of other sizes and at
# other offsets, and the same screen picker layout. The search and the stub are dm/tools/totk_screen_pick.py
MATCH_STUBS = {'main': [
    {'name': 'screen-pick model finalization lifetime',
     'build_id': '6fc84352f8ff29908d3e708f11be183a',
     'anchor': 'ModelComponent::tryFinalize max(last_drawn_frame) vs gsys frame counter',
     'others': totk_screen_pick.OTHERS, 'locate': totk_screen_pick.locate, 'stub': totk_screen_pick.stub,
     'reviewed': [
         {'mc': (0x88, 0x190, 9, 8, 0x6b08013f, 0x54000822),
          'mu': (0x48, 8, 9, 0x6b09011f, 0x1a9f27e0),
          'im': (0xe0, 8, 9, 21, 0x6b09011f, 0x1a9f27f5),
          'spr': (0x1ec, 21, 0xf9400aa1),
          'reg': (0xb4, 8, 0x52800048),
          'gmc': (0x44, 0, 8, 0x3aa2e30, True, 0x128, 0xf9400c08, 0xc50, 0x2c99110, 0x2c99120),
          'fw': (0x44, 20, 0xaa1403e0),
          'layout': (0x158, 0x28, 0x8, 0x10, 0x120, 0x128, 0x134, 0x24, 0x98, 0x80, 0xc0, 0x28, 0x10, 0x4, 0x10)},   # 1.4.3
     ]},
]}

# How general each patch is and could be (dm/tools/docs_patches.py "Binding", listed in docs/agents/game-patches.md): what, its binding now, the loosest it could have (goal),
# purpose, why; blocked or kept: why the gap stays open (cannot close yet, or left open on purpose); checked: what was checked on game files (else a judgement)
BINDING = [
    {'what': 'movie renderer: the decoded picture instead of the neural upscaler\'s', 'now': 'build', 'goal': 'game', 'purpose': 'frame rate',
     'why': 'a workaround: the networks cost 323 ms of GPU a movie frame on an Adreno 840; the game has the plain path itself, so the cut only takes it, and once the translated networks fit a movie frame the cut can go',
     'blocked': 'one build on hand; a function fingerprint could carry it over updates',
     'checked': '1.4.3 disassembly: the one caller, the draw\'s and the teardown\'s tests of the null renderer'},
    {'what': 'screen-pick model finalization lifetime', 'now': 'game', 'goal': 'game', 'purpose': 'race',
     'why': 'the same use-after-free as in the Switch version (0100F2C0115B6000), found by the same search: this main has the seven functions with other sizes and offsets and the same '
            'screen picker layout',
     'checked': '1.4.3 main: all seven functions located uniquely, the sites and the layout read in the disassembly, and the stub read as the rewriter wrote it. Played on an AYN Thor: '
                'Ultrahand and Recall selected and aimed for over two minutes at Lookout Landing, half of it walking and turning, no crash; the crash itself was not provoked without the stub'},
]
