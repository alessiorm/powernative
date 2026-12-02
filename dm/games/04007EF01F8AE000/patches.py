"""Fire Emblem Fortune's Weave v131072 (main db93b0125f4850601d61c3edde012f8e).

VARIANT_CUTS['43']: a native 4:3 mod (game.tsv `variant 43`, the launcher's Game settings › Aspect ratio). The game keeps its 16:9
window and scene sizes; its cameras take a 4:3 aspect and its UI is laid out for 4:3 inside the 16:9 frame, which the present then
shows at 4:3 (DM_VK_PICTURE_ASPECT=4:3: it fills a 4:3 screen and gets side bars on a 16:9 one). The words started as a .pchtxt
for Eden-family emulators (camera aspect, ui2d pane rules) and were extended here; each group below says what it fixes. The
original bytes are kept so the rewriter refuses another executable."""

# Minimap rotation: v11 pinned N_RotCenter's Z rotation (+0x44) at 180 degrees, taking the game's turning of the map with the camera for a
# fault. The game places the quest pins (N_Quest, outside N_RotCenter) with its own angle, so they slid across the pinned map while walking and
# turning, and the map was the wrong way round for the camera. N_RotCenter now only skips the pane rules (0x58f570) and keeps its rotation;
# the scissor fix below keeps the turning map inside its frame. Checked in Dagsion against 16:9 through a walk and a camera turn.
# Camera aspect and ui2d pane rules (v11). The ui2d rules: a pane at |y| >= 120 under a parent at global (0,0) moves 180 units toward
# the nearer top or bottom edge (the "edge rule"), a centred full-screen pane (>= 1896 x 960) gets its y scaled by 4/3 (the
# "overlay rule"), sliding 30x40 containers count as anchored; a few names are exempt (L_UnitIn*, L_Cursor*, L_Popup_*).
_V11 = [
    (0x00b51e38, '2118221e', '01102d1e', 'v11 camera and UI'),
    (0x0055b424, '00000000', '4c1440b9', 'v11 camera and UI'),
    (0x0055b428, '00000000', 'cd3a9752', 'v11 camera and UI'),
    (0x0055b42c, '00000000', '4d5ea772', 'v11 camera and UI'),
    (0x0055b430, '00000000', '9f010d6b', 'v11 camera and UI'),
    (0x0055b434, '00000000', 'c1250054', 'v11 camera and UI'),
    (0x0055b438, '00000000', '4c0040b9', 'v11 camera and UI'),
    (0x0055b43c, '00000000', '72100014', 'v11 camera and UI'),
    (0x0055f604, '00000000', '2d119152', 'v11 camera and UI'),
    (0x0055f608, '00000000', '0d51a772', 'v11 camera and UI'),
    (0x0055f60c, '00000000', '9f010d6b', 'v11 camera and UI'),
    (0x0055f610, '00000000', 'e116fe54', 'v11 camera and UI'),
    (0x0055f614, '00000000', '5a04c03d', 'v11 camera and UI'),
    (0x0055f618, '00000000', '1b102d1e', 'v11 camera and UI'),
    (0x0055f61c, '00000000', 'dbf8ff17', 'v11 camera and UI'),
    (0x0055d988, '00000000', '5a939b4f', 'v11 camera and UI'),
    (0x0055d98c, '00000000', '5a04803d', 'v11 camera and UI'),
    (0x0055d990, '00000000', '089840b9', 'v11 camera and UI'),
    (0x0055d994, '00000000', '40fcff17', 'v11 camera and UI'),
    (0x0055b8ec, '00000000', '089840b9', 'v11 camera and UI'),
    (0x0055b8f0, '00000000', '69040014', 'v11 camera and UI'),
    (0x0055ca90, '089840b9', '65faff17', 'v11 camera and UI'),
    (0x0058e724, '00000000', '0b5840f9', 'v11 camera and UI'),
    (0x0058e728, '00000000', 'cae98bd2', 'v11 camera and UI'),
    (0x0058e72c, '00000000', '4aeaadf2', 'v11 camera and UI'),
    (0x0058e730, '00000000', '8a6ec8f2', 'v11 camera and UI'),
    (0x0058e734, '00000000', 'aaccedf2', 'v11 camera and UI'),
    (0x0058e738, '00000000', '8c030014', 'v11 camera and UI'),
    (0x0058f568, '00000000', '7f010aeb', 'v11 camera and UI'),
    (0x0058f56c, '00000000', 'c1ae0954', 'v32: b.ne 0x5a2b44 (the part subtree check first; v11 had b.ne 0x586344)'),
    (0x0058f570, '00000000', 'c1fbff17', 'minimap: b 0x58e474 (N_RotCenter keeps the game rotation; v11 wrote 180 to +0x44)'),
    (0x00586344, '00000000', '890904b4', 'v11 camera and UI'),
    (0x00586348, '00000000', '101d40bd', 'v11 camera and UI'),
    (0x0058634c, '00000000', '110d40bd', 'v11 camera and UI'),
    (0x00586350, '00000000', '0822201e', 'v11 camera and UI'),
    (0x00586354, '00000000', '81031d54', 'v15: b.ne 0x5c03c4 (parent off y=0: N_Player_Bg*/N_Target_Bg* check; v11 had b.ne 0x58e474)'),
    (0x0058faa4, '00000000', '2822201e', 'v11 camera and UI'),
    (0x0058faa8, '00000000', '614eff54', 'v11 camera and UI'),
    (0x0058faac, '00000000', 'a6520014', 'v12: b 0x5a4544 (A_Contents check; v11 had mov x10, #0x5f4c)'),
    (0x0058fab0, '00000000', '6aa8aef2', 'v11 camera and UI'),
    (0x0058fab4, '00000000', '4a6ecef2', 'v11 camera and UI'),
    (0x0058fab8, '00000000', 'ea4deef2', 'v11 camera and UI'),
    (0x0058fabc, '00000000', '2a000014', 'v11 camera and UI'),
    (0x0058fb64, '00000000', '7f010aeb', 'v11 camera and UI'),
    (0x0058fb68, '00000000', '6048ff54', 'v11 camera and UI'),
    (0x0058fb6c, '00000000', 'aacaadf2', 'v11 camera and UI'),
    (0x0058fb70, '00000000', '2a8dcef2', 'v11 camera and UI'),
    (0x0058fb74, '00000000', '2ac9edf2', 'v11 camera and UI'),
    (0x0058fb78, '00000000', '73f3ff17', 'v11 camera and UI'),
    (0x0058c944, '00000000', '7f010aeb', 'v11 camera and UI'),
    (0x0058c948, '00000000', '00580154', 'v36: b.eq 0x58f448 (L_UnitIn*: the layout y test first; v11 had b.eq 0x58e474)'),
    (0x0058c94c, '00000000', '0aeaadf2', 'v11 camera and UI'),
    (0x0058c950, '00000000', '0aaecef2', 'v11 camera and UI'),
    (0x0058c954, '00000000', '0aeeebf2', 'v11 camera and UI'),
    (0x0058c958, '00000000', 'b31a0014', 'v11 camera and UI'),
    (0x00593424, '00000000', '7f010aeb', 'v11 camera and UI'),
    (0x00593428, '00000000', '6082fd54', 'v11 camera and UI'),
    (0x0059342c, '00000000', '2d698cd2', 'v11 camera and UI'),
    (0x00593430, '00000000', 'edcdadf2', 'v11 camera and UI'),
    (0x00593434, '00000000', 'cde8cdf2', 'v11 camera and UI'),
    (0x00593438, '00000000', '4d6eecf2', 'v11 camera and UI'),
    (0x0059343c, '00000000', '0a590014', 'v14: b 0x5a9864 (Player_/Target_Fade check; v11 had b 0x58f004)'),
    (0x0058f004, '00000000', '102a221e', 'v11 camera and UI'),
    (0x0058f008, '00000000', '7f010deb', 'v11 camera and UI'),
    (0x0058f00c, '00000000', 'c0adff54', 'v11 camera and UI'),
    (0x0058f010, '00000000', '0a5ea852', 'v11 camera and UI'),
    (0x0058f014, '00000000', '5201271e', 'v11 camera and UI'),
    (0x0058f018, '00000000', '11c2201e', 'v11 camera and UI'),
    (0x0058f01c, '00000000', '6dfdff17', 'v11 camera and UI'),
    (0x0058e5c4, '00000000', '8a66a852', 'v11 camera and UI'),
    (0x0058e5c8, '00000000', '5101271e', 'v11 camera and UI'),
    (0x0058e5cc, '00000000', 'a6ffff17', 'v11 camera and UI'),
    (0x0058e5d0, '00000000', '2022321e', 'v11 camera and UI'),
    (0x0058e5d4, '00000000', '0bf5ff54', 'v11 camera and UI'),
    (0x0058e5d8, '00000000', 'fbffff17', 'v11 camera and UI'),
    (0x0058e464, '00000000', '88640114', 'v28: b 0x5e7684 (the QuestTalk Wdw check before the edge move; v11 had fneg s19, s17)'),
    (0x0058e468, '00000000', '0822201e', 'v11 camera and UI'),
    (0x0058e46c, '00000000', '31ce331e', 'v11 camera and UI'),
    (0x0058e470, '00000000', '4228311e', 'v11 camera and UI'),
    (0x0058e474, '00000000', '0318472d', 'v11 camera and UI'),
    (0x0058e478, '00000000', '80010014', 'v11 camera and UI'),
    (0x0058ea74, '0318472d', '2cffff17', 'v11 camera and UI'),
    (0x005749c4, '00000000', '091040b9', 'v11 camera and UI'),
    (0x005749c8, '00000000', '2a119152', 'v11 camera and UI'),
    (0x005749cc, '00000000', '0a51a772', 'v11 camera and UI'),
    (0x005749d0, '00000000', '3f010a6b', 'v11 camera and UI'),
    (0x005749d4, '00000000', '81340354', 'v11 camera and UI'),
    (0x005749d8, '00000000', 'd3ffff17', 'v11 camera and UI'),
    (0x00574924, '00000000', '092440b9', 'v11 camera and UI'),
    (0x00574928, '00000000', 'ca3a9752', 'v11 camera and UI'),
    (0x0057492c, '00000000', '4a5ea772', 'v11 camera and UI'),
    (0x00574930, '00000000', '3f010a6b', 'v11 camera and UI'),
    (0x00574934, '00000000', '81390354', 'v11 camera and UI'),
    (0x00574938, '00000000', '0bffff17', 'v11 camera and UI'),
    (0x00574564, '00000000', '0008c03d', 'v11 camera and UI'),
    (0x00574568, '00000000', '01102d1e', 'v11 camera and UI'),
    (0x0057456c, '00000000', '0090814f', 'v11 camera and UI'),
    (0x00574570, '00000000', '0008803d', 'v11 camera and UI'),
    (0x00574574, '00000000', 'bc1a0014', 'v11 camera and UI'),
    (0x0057b064, '00000000', '008440ad', 'v11 camera and UI'),
    (0x0057b068, '00000000', 'afeeff17', 'v11 camera and UI'),
    (0x00576b20, '008440ad', 'a9f7ff17', 'v11 camera and UI'),
    (0x00586358, '00000000', '8ba9ff17', 'v11 camera and UI'),
    (0x00570984, '00000000', '2822201e', 'v11 camera and UI'),
    (0x0057098c, '00000000', '122840fd', 'v11 camera and UI'),
    (0x00570990, '00000000', 'aa9da852', 'v11 camera and UI'),
    (0x00570994, '00000000', '5301271e', 'v11 camera and UI'),
    (0x00570998, '00000000', '8b340014', 'v11 camera and UI'),
    (0x0057dbc4, '00000000', '4022331e', 'v11 camera and UI'),
    (0x0057dbcc, '00000000', '52060c5e', 'v11 camera and UI'),
    (0x0057dbd0, '00000000', '0a8ea852', 'v11 camera and UI'),
    (0x0057dbd4, '00000000', '5301271e', 'v11 camera and UI'),
    (0x0057dbd8, '00000000', '4022331e', 'v11 camera and UI'),
    (0x0057dbdc, '00000000', '1a050014', 'v11 camera and UI'),
    (0x0057f048, '00000000', '37330114', 'v18: b 0x5cbd24 (UnitPub check, then the v12 L_List check at 0x5a18a4)'),
    (0x0057f04c, '00000000', '4af5a772', 'v11 camera and UI'),
    (0x0057f050, '00000000', '5301271e', 'v11 camera and UI'),
    (0x0057f054, '00000000', '2108331e', 'v11 camera and UI'),
    (0x0056ce04, '00000000', '2c2940f9', 'v11 camera and UI'),
    (0x0056ce08, '00000000', '0a3ea8d2', 'v11 camera and UI'),
    (0x0056ce0c, '00000000', '0a44e8f2', 'v11 camera and UI'),
    (0x0056ce10, '00000000', '9f010aeb', 'v11 camera and UI'),
    (0x0056ce14, '00000000', '81951d54', 'v13: b.ne 0x5a80c4 (empty sliding parent check)'),
    (0x0056ce18, '00000000', 'dd0e0014', 'v11 camera and UI'),
    (0x00570988, '00000000', 'e123fe54', 'v11 camera and UI'),
    (0x0057dbc8, '00000000', 'eb051554', 'v12: b.lt 0x5a7c84 (tall-pane overlay check; v11 had b.lt 0x58faac)'),
    (0x0057f044, '00000000', '0bd12554', 'v18: b.lt 0x5caa64 (under 960 tall: the Fade check; v11 had b.lt 0x58faac)'),
    (0x0057f058, '00000000', '95420014', 'v11 camera and UI'),
]

# v12 UI fixes, with the v11 entry words at 0x57f048 and 0x58faac above redirected:

# - L_List: v10's full-screen overlay rule (centred pane >= 1896x960 gets y scale x4/3) caught the Base Menu's 2694x1120 list container;
#   the game places the menu cursor at (target global - parent global) without the parent's scale, so the cursor drifted further below
#   the selected entry with every step down. Panes whose name starts with L_Li are now left unscaled (caves 0x5a18a4, 0x5a3c84).
# - A_Contents: v4's HUD rule (|y| >= 120 under a parent at (0,0) moves 180 units toward the edge) moved dialog text (T_Text at y 180 in
#   A_Contents) out of its window ("You cannot fast-travel at this time." above the box). Children of A_Contents are now left in place
#   (caves 0x5a4544, 0x5a6864). Both found by reading the live pane trees in a PC emulator and verified there.

_UI_V12 = [

    (0x005a18a4, '00000000', '0ab040b9', 'v12: ldr w10, [x0, #0xb0]'),

    (0x005a18a8, '00000000', '5201271e', 'v12: fmov s18, w10'),

    (0x005a18ac, '00000000', '8ae98b52', 'v12: mov w10, #0x5f4c'),

    (0x005a18b0, '00000000', '8a29ad72', 'v12: movk w10, #0x694c, lsl #16'),

    (0x005a18b4, '00000000', '5301271e', 'v12: fmov s19, w10'),

    (0x005a18b8, '00000000', '4022331e', 'v12: fcmp s18, s19'),

    (0x005a18bc, '00000000', 'f2080014', 'v12: b #0x5a3c84'),

    (0x005a3c84, '00000000', '40f1f554', 'v12: b.eq #0x58faac'),

    (0x005a3c88, '00000000', '6a559552', 'v12: mov w10, #0xaaab'),

    (0x005a3c8c, '00000000', '7eac0114', 'v32: b 0x60ee84 (the Parts pane check before the stretch; v12 had b #0x57f04c)'),

    (0x005a4544, '00000000', '2c5940f9', 'v12: ldr x12, [x9, #0xb0]'),

    (0x005a4548, '00000000', '2ae88bd2', 'v12: mov x10, #0x5f41'),

    (0x005a454c, '00000000', '6ae8adf2', 'v12: movk x10, #0x6f43, lsl #16'),

    (0x005a4550, '00000000', 'ca8dcef2', 'v12: movk x10, #0x746e, lsl #32'),

    (0x005a4554, '00000000', 'aaccedf2', 'v12: movk x10, #0x6e65, lsl #48'),

    (0x005a4558, '00000000', '9f010aeb', 'v12: cmp x12, x10'),

    (0x005a455c, '00000000', 'da7c0014', 'v16: b 0x5c38c4 (A_Contents / N_Status parent check; v12 had b 0x5a6864)'),

    (0x005a6864, '00000000', '80e0f354', 'v12: b.eq #0x58e474'),

    (0x005a6868, '00000000', '8ae98bd2', 'v12: mov x10, #0x5f4c'),

    (0x005a686c, '00000000', '91a4ff17', 'v12: b #0x58fab0'),

    # Tall overlays: v10 scaled a centred pane only when it was at least 1896 wide AND 960 tall; the shop's Fade01 (958x1080, the left
    # half dimmer) failed the width test and stayed short. A pane at least 1080 tall now passes alone (cave 0x5a7c84)
    (0x005a7c84, '00000000', '53060c5e', 'v12: mov s19, v18.s[1]'),
    (0x005a7c88, '00000000', 'ea90a852', 'v12: mov w10, #0x44870000 (1080.0)'),
    (0x005a7c8c, '00000000', '5101271e', 'v12: fmov s17, w10'),
    (0x005a7c90, '00000000', '6022311e', 'v12: fcmp s19, s17'),
    (0x005a7c94, '00000000', 'caf9ea54', 'v12: b.ge 0x57dbcc'),
    (0x005a7c98, '00000000', '859fff17', 'v12: b 0x58faac'),
]


# The Armorer's Buy/Sell and message panes have empty parents that slide horizontally.
# Apply the same vertical anchor during their slide as when they reach x=0.
_UI_V13 = [
    (0x005a80c4, '00000000', '30460014', 'v15: b 0x5b9984 (sliding parent 0x0 or 422x4; v13 had cbnz x12, 0x58e474)'),
    (0x005a80c8, '00000000', '3122ff17', 'v13: b 0x57098c'),
]


# v14: combat HUD smoke. The combat screen's Player_Fade / Target_Fade (960x536 smoky bands at y -40 in N_*_Bg) sit
# under a parent at (0,0) but have |y| < 120, so v4's edge rule left them while the names, HP bars and stats above them moved 180 toward
# the bottom edge: the smoke floated above the text. Panes named Player_Fade / Target_Fade now always take the move (caves 0x5a9864,
# 0x5b0744, 0x5b0be4: compare the pane name's first 8 bytes, then 'ade'; join the IconForc* path at 0x58e5c4). Verified in a PC emulator.
_UI_V14 = [
    (0x005a9864, '00000000', '0a8a8dd2', 'v14: mov x10, #0x6c50'),
    (0x005a9868, '00000000', '2a2caff2', 'v14: movk x10, #0x7961, lsl #16'),
    (0x005a986c, '00000000', 'aa4ccef2', 'v14: movk x10, #0x7265, lsl #32'),
    (0x005a9870, '00000000', 'eacbe8f2', 'v14: movk x10, #0x465f, lsl #48'),
    (0x005a9874, '00000000', '7f010aeb', 'v14: cmp x11, x10'),
    (0x005a9878, '00000000', '609b0354', 'v14: b.eq #0x5b0be4'),
    (0x005a987c, '00000000', 'b21b0014', 'v14: b #0x5b0744'),
    (0x005b0744, '00000000', '8a2a8cd2', 'v14: mov x10, #0x6154'),
    (0x005b0748, '00000000', '4aeeacf2', 'v14: movk x10, #0x6772, lsl #16'),
    (0x005b074c, '00000000', 'aa8ccef2', 'v14: movk x10, #0x7465, lsl #32'),
    (0x005b0750, '00000000', 'eacbe8f2', 'v14: movk x10, #0x465f, lsl #48'),
    (0x005b0754, '00000000', '7f010aeb', 'v14: cmp x11, x10'),
    (0x005b0758, '00000000', '60240054', 'v14: b.eq #0x5b0be4'),
    (0x005b075c, '00000000', '2a7aff17', 'v14: b #0x58f004'),
    (0x005b0be4, '00000000', '0cb840b9', 'v14: ldr w12, [x0, #0xb8]'),
    (0x005b0be8, '00000000', '2a8c8c52', 'v14: mov w10, #0x6461'),
    (0x005b0bec, '00000000', 'aa0ca072', 'v14: movk w10, #0x65, lsl #16'),
    (0x005b0bf0, '00000000', '9f010a6b', 'v14: cmp w12, w10'),
    (0x005b0bf4, '00000000', '8120ef54', 'v14: b.ne #0x58f004'),
    (0x005b0bf8, '00000000', '102a221e', 'v14: fadd s16, s16, s2'),
    (0x005b0bfc, '00000000', '7276ff17', 'v14: b #0x58e5c4'),
]

# Scissor panes at 4:3 (with the v11 words): ui2d's scissor-pane draw (main+0x5975a0) turns the pane's global matrix into a pixel
# scissor without the v11 UI squeeze, so the Dagsion minimap's S_Scissor (256x256 at y 553) clipped 1626,0 256x115 instead of
# 29..221: the map spilled above its frame and its lower half was cut (also in PC emulators). On a screen-sized target (16:9, at least
# 720 high: handheld 1920x1080, docked 2048x1152, 1280x720; s5 x s4 is the target's size) the pane's y scale (s16) and y translation
# (s6) get the same 0.75 as the projection; other targets keep the game's scissor. Caves 0x59afa4 and 0x59c544 (7 words each, all used)
_SCISSOR43 = [
    (0x005975ec, '450c251e', '6e0e0014', 'scissor 4:3: b 0x59afa4'),
    (0x0059afa4, '00000000', '450c251e', 'scissor 4:3: fcsel s5, s2, s5, eq (moved)'),
    (0x0059afa8, '00000000', '8a00381e', 'scissor 4:3: fcvtzs w10, s4 (target height)'),
    (0x0059afac, '00000000', 'a900381e', 'scissor 4:3: fcvtzs w9, s5 (target width)'),
    (0x0059afb0, '00000000', '5f410b71', 'scissor 4:3: cmp w10, #720'),
    (0x0059afb4, '00000000', 'eb31fe54', 'scissor 4:3: b.lt 0x5975f0'),
    (0x0059afb8, '00000000', '4a6d1c53', 'scissor 4:3: lsl w10, w10, #4 (height x 16)'),
    (0x0059afbc, '00000000', '62050014', 'scissor 4:3: b 0x59c544'),
    (0x0059c544, '00000000', '290d090b', 'scissor 4:3: add w9, w9, w9, lsl #3 (width x 9)'),
    (0x0059c548, '00000000', '3f010a6b', 'scissor 4:3: cmp w9, w10 (16:9)'),
    (0x0059c54c, '00000000', '2185fd54', 'scissor 4:3: b.ne 0x5975f0'),
    (0x0059c550, '00000000', '15102d1e', 'scissor 4:3: fmov s21, #0.75'),
    (0x0059c554, '00000000', '100a351e', 'scissor 4:3: fmul s16, s16, s21'),
    (0x0059c558, '00000000', 'c608351e', 'scissor 4:3: fmul s6, s6, s21'),
    (0x0059c55c, '00000000', '25ecff17', 'scissor 4:3: b 0x5975f0'),
]

# v15:
# - EXP panel pop-in: Battle_Exp_In slides N_IO (422x4) from x -100 to 0; v11/v13 only treat 30x40 and 0x0 sliding parents as anchored,
#   so for the slide the name/EXP panel sat at its 16:9 height and jumped 180 down at x=0. 422x4 parents now count too (cave 0x5b9984).
# - Combat HUD flag and smoke: N_Player_Bg / N_Target_Bg (and *_Bg_Pos) animate between y 0 and -80. At -80 the edge rule skipped all
#   their children (it needs a parent at global y 0), so IconForcesSymbol_*, *_Bg00/01 and *_Fade stayed 180 above the moved names and
#   battle report (forecast, Blaze Arts, some combat phases). Under those parents the rule now runs as under (0,0); their own -80 is below
#   the 120 threshold, so nothing moves twice (caves 0x5c03c4, 0x5c2ce4, 0x5c3284). Found from the layouts in Layout/Battle.arc and the live pane trees.
_UI_V15 = [
    (0x005b9984, '00000000', '4c80dbb4', 'v15: cbz x12, 0x57098c (0x0 parent: anchor)'),
    (0x005b9988, '00000000', '6a7aa8d2', 'v15: x10 = 422x4 (Battle_Exp N_IO / N_Animal_IO)'),
    (0x005b998c, '00000000', '0a10e8f2', 'v15: movk x10, #0x4080, lsl #48'),
    (0x005b9990, '00000000', '9f010aeb', 'v15: cmp x12, x10'),
    (0x005b9994, '00000000', 'c07fdb54', 'v15: b.eq 0x57098c (422x4 parent: anchor)'),
    (0x005b9998, '00000000', 'b752ff17', 'v15: b 0x58e474 (other parents: leave)'),
    (0x005c03c4, '00000000', '2c5940f9', 'v15: ldr x12, [x9, #0xb0] (parent name)'),
    (0x005c03c8, '00000000', 'cae98bd2', 'v15: x10 = "N_Player"'),
    (0x005c03cc, '00000000', '0a8aadf2', 'v15: movk x10, #0x6c50, lsl #16'),
    (0x005c03d0, '00000000', '2a2ccff2', 'v15: movk x10, #0x7961, lsl #32'),
    (0x005c03d4, '00000000', 'aa4ceef2', 'v15: movk x10, #0x7265, lsl #48'),
    (0x005c03d8, '00000000', 'cde98bd2', 'v15: x13 = "N_Target"'),
    (0x005c03dc, '00000000', '420a0014', 'v15: b 0x5c2ce4'),
    (0x005c2ce4, '00000000', '8d2aacf2', 'v15: movk x13, #0x6154, lsl #16'),
    (0x005c2ce8, '00000000', '4deeccf2', 'v15: movk x13, #0x6772, lsl #32'),
    (0x005c2cec, '00000000', 'ad8ceef2', 'v15: movk x13, #0x7465, lsl #48'),
    (0x005c2cf0, '00000000', '9f010aeb', 'v15: cmp x12, x10'),
    (0x005c2cf4, '00000000', '84114dfa', 'v15: ccmp x12, x13, #4, ne (N_Player or N_Target)'),
    (0x005c2cf8, '00000000', '611b0854', 'v21: b.ne 0x5d3064 (other parents: the footer tolerance, then leave; v15 had b.ne 0x58e474)'),
    (0x005c2cfc, '00000000', '62010014', 'v15: b 0x5c3284'),
    (0x005c3284, '00000000', '2cb940b9', 'v15: ldr w12, [x9, #0xb8] (name bytes 8..11)'),
    (0x005c3288, '00000000', '8c5d0012', 'v15: and w12, w12, #0xffffff'),
    (0x005c328c, '00000000', 'ea4b8852', 'v15: w10 = "_Bg"'),
    (0x005c3290, '00000000', 'ea0ca072', 'v15: movk w10, #0x67, lsl #16'),
    (0x005c3294, '00000000', '9f010a6b', 'v15: cmp w12, w10'),
    (0x005c3298, '00000000', 'e18ee554', 'v15: b.ne 0x58e474'),
    (0x005c329c, '00000000', 'bab5fe17', 'v15: b 0x570984 (N_*_Bg / N_*_Bg_Pos: edge rule as under (0,0))'),
]

# v16: level-up window. Common_LvUpStatusWdw's T_UnitName (y 258 under N_Status at (0,0)) took v4's 180 move while its
# window Wdw_Status (y 90) and the stat rows (y <= 118) did not: the unit's name floated above the panel. Children of a parent named
# exactly N_Status are now left in place (caves 0x5c38c4, 0x5c6a24, entry 0x5a455c after the A_Contents check).
_UI_V16 = [
    (0x005c38c4, '00000000', '805de554', 'v16: b.eq 0x58e474 (A_Contents children: leave)'),
    (0x005c38c8, '00000000', 'cae98bd2', 'v16: x10 = "N_Status"'),
    (0x005c38cc, '00000000', '6a8aaef2', 'v16: movk x10, #0x7453, lsl #16'),
    (0x005c38d0, '00000000', '2a8ccef2', 'v16: movk x10, #0x7461, lsl #32'),
    (0x005c38d4, '00000000', 'aa6eeef2', 'v16: movk x10, #0x7375, lsl #48'),
    (0x005c38d8, '00000000', '9f010aeb', 'v16: cmp x12, x10'),
    (0x005c38dc, '00000000', '520c0014', 'v16: b 0x5c6a24'),
    (0x005c6a24, '00000000', '011f0054', 'v17: b.ne 0x5c6e04 (not N_Status: L_UnitIn* check; v16 had b.ne 0x5a6868)'),
    (0x005c6a28, '00000000', '2ce14239', 'v16: ldrb w12, [x9, #0xb8] (name byte 8)'),
    (0x005c6a2c, '00000000', '4cd2e334', 'v16: cbz w12, 0x58e474 (exactly N_Status: leave)'),
    (0x005c6a30, '00000000', '8e7fff17', 'v16: b 0x5a6868'),
]

# v17: unit detail screen (X on a unit). Battle_UnitInfoDetail's L_UnitInfo (3400x1625) takes v10's x4/3 y stretch; inside
# it the header L_UnitInfoDetail is exempt from v4's move by v11's L_UnitIn name rule, but its sibling N_Status (the stat windows, y 226)
# was stretched and moved, so the windows rode 240 up into the header. Children of a parent named L_UnitIn* are now left in place, as
# the pane itself is (cave 0x5c6e04 after the v16 N_Status check). The only other such parent at (0,0) (L_UnitInfo00) has children
# within +-120, so it is unchanged. Found from the live pane trees.
_UI_V17 = [
    (0x005c6e04, '00000000', '8ae98bd2', 'v17: x10 = "L_UnitIn"'),
    (0x005c6e08, '00000000', 'aacaadf2', 'v17: movk x10, #0x6e55, lsl #16'),
    (0x005c6e0c, '00000000', '2a8dcef2', 'v17: movk x10, #0x7469, lsl #32'),
    (0x005c6e10, '00000000', '2ac9edf2', 'v17: movk x10, #0x6e49, lsl #48'),
    (0x005c6e14, '00000000', '9f010aeb', 'v17: cmp x12, x10'),
    (0x005c6e18, '00000000', 'e0b2e354', 'v17: b.eq 0x58e474 (children of L_UnitIn*: leave)'),
    (0x005c6e1c, '00000000', 'd22d0014', 'v20: b 0x5d2564 (MenuItemList check; v17 had b 0x5a6868)'),
]

# v18: obelisks (Obelisk_Hero). The darkening Fade (1920x856 at y -112) is under the overlay rule's 960 and under the edge rule's 120, so it
# kept its 16:9 extent and the 4:3 screen's bottom 180 units stayed lit; a full-width pane named exactly Fade now takes the overlay's x4/3
# (cave 0x5caa64, from 0x57f044). The Flame Lord art UnitPub (1000x1110, taller than 1080) was caught by the overlay rule and drawn 4/3 too
# tall; a pane named exactly UnitPub is now left unscaled (cave 0x5cbd24, from 0x57f048).
# v19: the obelisk Fade is also moved 180 down (its 4/3 stretch about its own centre left the bottom lit), caves 0x5caa64, 0x5cd904.
_UI_V18 = [
    (0x005caa64, '00000000', 'ca288c52', 'v19: w10 = "Fade" (name bytes 0..3)'),
    (0x005caa68, '00000000', '8aacac72', 'v19: movk w10, #0x6564, lsl #16'),
    (0x005caa6c, '00000000', '7f010a6b', 'v19: cmp w11, w10'),
    (0x005caa70, '00000000', 'e181e254', 'v19: others: as before'),
    (0x005caa74, '00000000', '7f1d60f2', 'v19: name byte 4 is the end'),
    (0x005caa78, '00000000', 'a181e254', 'v19: b.ne 0x58faac'),
    (0x005caa7c, '00000000', 'a20b0014', 'v19: b 0x5cd904'),
    (0x005cd904, '00000000', '8a66b852', 'v19: -180.0'),
    (0x005cd908, '00000000', '5301271e', 'v19: fmov s19, w10'),
    (0x005cd90c, '00000000', '4228331e', 'v19: Fade moved 180 down (to the 4:3 bottom edge)'),
    (0x005cd910, '00000000', '13102f1e', 'v19: fmov s19, #1.5'),
    (0x005cd914, '00000000', '2108331e', 'v19: and stretched 1.5x tall: it covers the 4:3 screen'),
    (0x005cd918, '00000000', 'd702ff17', 'v19: no further rule'),
    (0x005cbd24, '00000000', 'aaca8dd2', 'v18: x10 = "UnitPub"'),
    (0x005cbd28, '00000000', '2a8daef2', 'v18: movk x10, #0x7469, lsl #16'),
    (0x005cbd2c, '00000000', '0aaacef2', 'v18: movk x10, #0x7550, lsl #32'),
    (0x005cbd30, '00000000', '4a0ce0f2', 'v18: movk x10, #0x62, lsl #48'),
    (0x005cbd34, '00000000', '7f010aeb', 'v18: cmp x11, x10'),
    (0x005cbd38, '00000000', 'a0ebe154', 'v18: b.eq 0x58faac (UnitPub, the hero art: not stretched)'),
    (0x005cbd3c, '00000000', '5a2a0014', 'v22: b 0x5d66a4 (L_SpotDetail and L_Info checks; v18 had b 0x5a18a4)'),
]

# v20: choice boxes (Common_Choice: MenuItemList holds L_MenuItem00..03 at y 210 / 90 / -30 / -150). The edge rule moved only the
# outer two, so the choices split apart; children of a parent named MenuItem* are now left together (cave 0x5d2564 after v17).
_UI_V20 = [
    (0x005d2564, '00000000', 'aaa98cd2', 'v20: x10 = "MenuItem"'),
    (0x005d2568, '00000000', 'caadaef2', 'v20: movk x10, #0x756e, lsl #16'),
    (0x005d256c, '00000000', '2a89cef2', 'v20: movk x10, #0x7449, lsl #32'),
    (0x005d2570, '00000000', 'aaacedf2', 'v20: movk x10, #0x6d65, lsl #48'),
    (0x005d2574, '00000000', '9f010aeb', 'v20: cmp x12, x10'),
    (0x005d2578, '00000000', 'e0f7dd54', 'v20: children of MenuItem* (choice lists): leave together'),
    (0x005d257c, '00000000', 'cb010014', 'v27: b 0x5d2ca8 (children of L_Info; v20 had b 0x5a6868)'),
]

# v21: the footer key help (Common_Footer: N_Footer > A_KeyHelp at y -520, the talk window's Text Log / Hide UI / Auto-Advance) jumped
# 180 up for a few frames whenever it opened or closed: Footer_In / Footer_Out move N_Footer by y -4, so its parent was off (0,0) and the
# edge rule let go. A parent whose global y is within 4 of 0 now counts as at (0,0) (cave 0x5d3064, from the v15 parent checks' exit).
_UI_V21 = [
    (0x005d3064, '00000000', '0c02261e', 'v21: fmov w12, s16 (parent global y)'),
    (0x005d3068, '00000000', '8c790012', 'v21: and w12, w12, #0x7fffffff (|y|)'),
    (0x005d306c, '00000000', '0a10a852', 'v21: mov w10, #0x40800000 (4.0)'),
    (0x005d3070, '00000000', '9f010a6b', 'v21: cmp w12, w10'),
    (0x005d3074, '00000000', '89c8ce54', 'v21: b.ls 0x570984 (|y| <= 4: edge rule as under (0,0))'),
    (0x005d3078, '00000000', 'ffecfe17', 'v21: b 0x58e474 (others: leave)'),
]

# v22: travel map spot info (Gmap_UI: N_SpotDetail > L_SpotDetail, 2548x1395, holding Gmap_UI_SpotDetail's Bg, N_Img and N_Info at y 540).
# v10's overlay rule stretched L_SpotDetail 4/3 tall and v4's edge rule moved its children, so the info text, the level pills and the ore list
# came out tall and off the top while the dark backdrop (Bg, sized by the game to N_DummyMargin's global y against a hard 540, the 16:9 top
# edge) stopped short and the ore list spilled below it. L_SpotDe* is now left unscaled by the overlay rule (cave 0x5d66a4, after v18's UnitPub
# check), and the backdrop sizing uses 720, the 4:3 top edge (0x168ed78). Checked on the device at Dagsion and Niraga Mine against 16:9.
# v23: quest panels (Common_Quest, Common_QuestTalk: L_Info 1634x1096; Common_TutorialMenu: L_Info 1766x1080). The overlay rule caught them
# as full-screen (>= 1080 tall) and stretched them 4/3, so the quest offer, the Quest List and the tutorials looked tall. A pane named exactly
# L_Info is now left unscaled and moved 180 up, so its top meets the 4:3 top as the list beside it does (caves 0x5d7de4, 0x5d7988; the move
# ends the rules for the pane, as v19's Fade does, or the edge rule would move it again). Checked on the Quest List and the Tutorials.
_UI_V22 = [
    (0x0168ed78, 'e880a852', '8886a852', 'v22: mov w8, #0x44340000 (720.0, the 4:3 top edge, for the spot info backdrop; was 540.0)'),
    (0x005d66a4, '00000000', '8ae98bd2', 'v22: x10 = "L_SpotDe"'),
    (0x005d66a8, '00000000', '6a0aaef2', 'v22: movk x10, #0x7053, lsl #16'),
    (0x005d66ac, '00000000', 'ea8dcef2', 'v22: movk x10, #0x746f, lsl #32'),
    (0x005d66b0, '00000000', '8aa8ecf2', 'v22: movk x10, #0x6544, lsl #48'),
    (0x005d66b4, '00000000', '7f010aeb', 'v22: cmp x11, x10'),
    (0x005d66b8, '00000000', 'a09fdc54', 'v22: b.eq 0x58faac (L_SpotDetail: not stretched)'),
    (0x005d66bc, '00000000', 'ca050014', 'v23: b 0x5d7de4 (L_Info check)'),
    (0x005d7de4, '00000000', 'd8faff17', 'v23: b #0x5d6944 (v23: pane exactly L_Info, name and NUL only)'),
    (0x005d7de8, '00000000', '2ac9adf2', 'v23: movk x10, #0x6e49, lsl #16'),
    (0x005d7dec, '00000000', 'caeccdf2', 'v23: movk x10, #0x6f66, lsl #32'),
    (0x005d7df0, '00000000', '7f010aeb', 'v23: cmp x11, x10'),
    (0x005d7df4, '00000000', '80dcfd54', 'v28: b.eq 0x5d3984 (RootPane check; v23 had b.eq 0x5d7988)'),
    (0x005d7df8, '00000000', 'ab78fe17', 'v24: b 0x5760a4 name checks (L_EquipL, N_Pos, MenuItem, Viewport, L_Scroll), then the v12 L_List check at 0x5a18a4; v23 had b 0x5a18a4'),
    (0x005d7988, '00000000', '8a66a852', 'v23: mov w10, #0x43340000 (180.0)'),
    (0x005d798c, '00000000', '5301271e', 'v23: fmov s19, w10'),
    (0x005d7990, '00000000', '4228331e', 'v23: fadd s2, s2, s19 (L_Info: 180 up, not stretched)'),
    (0x005d7994, '00000000', 'b8dafe17', 'v23: b 0x58e474 (no further rule)'),
]

# v24: big panels that are not full-screen layers (found from the romfs layouts, Layout/*.arc, after players' reports on 0.3.22): v10's overlay rule
# (>= 1896x960 or >= 1080 tall under an anchored parent) stretched them 4/3 tall: the item lists (Common_SendUnitItem / Equip_*: L_EquipList*,
# 1770x1132 under the sliding Left anchor: the gift list's top went off screen), the result telops (Common_TlpResult: N_Pos 500x1200, holding Quest
# Complete, class mastered and ability learned), the dialogue choices (Common_Choice: MenuItemList 1920x1080), the dialogue history (Common_TalkLog:
# the 1500x1080 Viewport scissor and its L_ScrollBar). Names starting with L_EquipL, MenuItem, Viewport, L_Scroll and the name N_Pos now skip the
# stretch and keep the other rules (caves 0x5760a4, 0x5b4d04, 0x566484, 0x55fd44, 0x55f444: 7 words each, chained after v23's L_Info check).
# v29: L_UnitInfo 3400x1625 (Common_UnitInfoScout, Battle_UnitInfoDetail) sits under a Left anchor at y 0 while the Right panel beside it (anchor y 446)
# takes the edge move, so the left column stood 180 below the right one at 4:3; it now moves up by the same shape shift (v23's L_Info move, 0x5d7988).
# v26: also L_UnitIn* (Common_UnitInfoScout's L_UnitInfo 3400x1625: Character Info when recruiting, stretched tall; v17 already keeps its children in place),
# cave 0x55a9a4 after the L_Scroll check.
# v35: the result telops (Quest Complete, class mastered, ability learned after training, items acquired) still came out 4/3 tall now and then
# on the phone: Common_TlpResult is built anew for each telop, and its first layout pass can run before N_Pos has its name, so v24's name test
# missed it and the game kept the stretched matrix (the same race as v32 / v34). N_Pos is now told by its layout height, 1200, set when the
# pane is made; no other pane in the game's layouts is 1200 tall (cave 0x5b4d04, same place in the chain).
_UI_V24 = [
    (0x005760a4, '00000000', '8ae98bd2', 'v24: L_EquipL not stretched'),
    (0x005760a8, '00000000', 'aa28aef2', 'v24: movk x10, #0x7145, lsl #16'),
    (0x005760ac, '00000000', 'aa2ecdf2', 'v24: movk x10, #0x6975, lsl #32'),
    (0x005760b0, '00000000', '0a8ee9f2', 'v24: movk x10, #0x4c70, lsl #48'),
    (0x005760b4, '00000000', '7f010aeb', 'v24: cmp x11, x10'),
    (0x005760b8, '00000000', 'a0cf0c54', 'v24: b.eq #0x58faac'),
    (0x005760bc, '00000000', '12fb0014', 'v24: b #0x5b4d04'),
    (0x005b4d04, '00000000', '0aac4079', 'v35: ldrh w10, [x0, #0x56] (top half of the pane height; v24 tested the name N_Pos)'),
    (0x005b4d08, '00000000', '4a114051', 'v35: sub w10, w10, #0x4000'),
    (0x005b4d0c, '00000000', '5f591271', 'v35: cmp w10, #0x496 (height 1200 to 1201.99: Common_TlpResult N_Pos, the only pane that tall)'),
    (0x005b4d10, '00000000', 'e06ced54', 'v35: b.eq 0x58faac (the result telops: not stretched)'),
    (0x005b4d14, '00000000', 'dcc5fe17', 'v35: b 0x566484 (the MenuItem check, as before)'),
    (0x005b4d18, '00000000', '1f2003d5', 'v35: nop'),
    (0x005b4d1c, '00000000', '1f2003d5', 'v35: nop'),
    (0x00566484, '00000000', 'aaa98cd2', 'v24: MenuItem not stretched'),
    (0x00566488, '00000000', 'caadaef2', 'v24: movk x10, #0x756e, lsl #16'),
    (0x0056648c, '00000000', '2a89cef2', 'v24: movk x10, #0x7449, lsl #32'),
    (0x00566490, '00000000', 'aaacedf2', 'v24: movk x10, #0x6d65, lsl #48'),
    (0x00566494, '00000000', '7f010aeb', 'v24: cmp x11, x10'),
    (0x00566498, '00000000', 'a0b01454', 'v24: b.eq #0x58faac'),
    (0x0056649c, '00000000', '2ae6ff17', 'v24: b #0x55fd44'),
    (0x0055fd44, '00000000', 'ca2a8dd2', 'v24: Viewport not stretched'),
    (0x0055fd48, '00000000', 'aaecaef2', 'v24: movk x10, #0x7765, lsl #16'),
    (0x0055fd4c, '00000000', '0aeecdf2', 'v24: movk x10, #0x6f70, lsl #32'),
    (0x0055fd50, '00000000', '4a8eeef2', 'v24: movk x10, #0x7472, lsl #48'),
    (0x0055fd54, '00000000', '7f010aeb', 'v24: cmp x11, x10'),
    (0x0055fd58, '00000000', 'a0ea1754', 'v24: b.eq #0x58faac'),
    (0x0055fd5c, '00000000', 'bafdff17', 'v24: b #0x55f444'),
    (0x0055f444, '00000000', '8ae98bd2', 'v24: L_Scroll not stretched'),
    (0x0055f448, '00000000', '6a6aacf2', 'v24: movk x10, #0x6353, lsl #16'),
    (0x0055f44c, '00000000', '4aeecdf2', 'v24: movk x10, #0x6f72, lsl #32'),
    (0x0055f450, '00000000', '8a8dedf2', 'v24: movk x10, #0x6c6c, lsl #48'),
    (0x0055f454, '00000000', '7f010aeb', 'v24: cmp x11, x10'),
    (0x0055f458, '00000000', 'a0321854', 'v24: b.eq #0x58faac'),
    (0x0055f45c, '00000000', '52edff17', 'v26: b 0x55a9a4 (L_UnitIn check; v24 had b 0x5a18a4)'),
    (0x0055a9a4, '00000000', '8ae98bd2', 'v26: L_UnitIn* (Character Info) not stretched'),
    (0x0055a9a8, '00000000', 'aacaadf2', 'v26: movk x10, #0x6e55, lsl #16'),
    (0x0055a9ac, '00000000', '2a8dcef2', 'v26: movk x10, #0x7469, lsl #32'),
    (0x0055a9b0, '00000000', '2ac9edf2', 'v26: movk x10, #0x6e49, lsl #48'),
    (0x0055a9b4, '00000000', '7f010aeb', 'v26: cmp x11, x10'),
    (0x0055a9b8, '00000000', '807e3e54', 'v29: b.eq #0x5d7988 (L_UnitIn*: not stretched and moved up by the shape shift, as the Right panel beside it; v26 had b.eq 0x58faac)'),
    (0x0055a9bc, '00000000', 'ba1b0114', 'v26: b #0x5a18a4'),
]

# v25: UI placed on a 3D position (the unit type / status icons in battle; any pane the game anchors to a world point). The engine's world-to-screen helper
# (main+0xb81b4c..: the point through the camera, divided by w, then x * 960 + 960, y * 540 + 540 on a 1920x1080 canvas, normalised again for the layout) used the
# 16:9 half-height, but the 4:3 layout is 1440 high and squeezed into the frame, so the icons sat 3/4 as far from the centre as their units (players' report on
# 0.3.22). The y half-height is now 960 x the camera's height / width (the Screen shape cam word: 720 at 4:3, 540 at 16:9), the centre stays 540 (cave 0xb785e4).
_UI_V25 = [
    (0x00b81c00, '0201271e', '79daff17', 'v25: b 0xb785e4 (world-to-screen y: half-height from the shape)'),
    (0x00b785e4, '00000000', '0201271e', 'v25: fmov s2, w8'),
    (0x00b785e8, '00000000', '70d5ec1c', 'v25: ldr s16, #0xb52094'),
    (0x00b785ec, '00000000', '088ea852', 'v25: mov w8, #0x44700000'),
    (0x00b785f0, '00000000', '1101271e', 'v25: fmov s17, w8'),
    (0x00b785f4, '00000000', '100a311e', 'v25: fmul s16, s16, s17'),
    (0x00b785f8, '00000000', '0008101f', 'v25: fmadd s0, s0, s16, s2'),
    (0x00b785fc, '00000000', '83250014', 'v25: b #0xb81c08'),
]

# v27: quest turn-in window (Common_QuestTalk > L_Info > Common_QuestInfo's N_Body, holding the quote, Objective and Reward). v23 moves L_Info 180 up and
# ends its rules; its children are not edge-moved while L_Info's global y is 180, but on a frame where that move was not yet in the parent's global matrix
# they took v4's edge move too and kept it: now and then the contents sat 180 higher than the box, the quest title off the top (seen on the Nova in one of
# four openings of the same turn-in, never at 16:9). Children of a parent named exactly L_Info now stay in place (cave 0x5d2ca8, after v20's MenuItem check).
_UI_V27 = [
    (0x005d2ca8, '00000000', 'f7140014', 'v27: b #0x5d8084 (v27: parent exactly L_Info, name and NUL only)'),
    (0x005d2cac, '00000000', '2ac9adf2', 'v27: movk x10, #0x6e49, lsl #16'),
    (0x005d2cb0, '00000000', 'caeccdf2', 'v27: movk x10, #0x6f66, lsl #32'),
    (0x005d2cb4, '00000000', '9f010aeb', 'v27: cmp x12, x10'),
    (0x005d2cb8, '00000000', 'e0bddd54', 'v27: b.eq #0x58e474'),
    (0x005d2cbc, '00000000', '0b66fb17', 'v38: b 0x4ac4e8 (the world-anchored container checks; v27 had b #0x5a6868)'),
]

# v28: the quest turn-in and offer window (Common_QuestTalk) has its L_Info right under RootPane, with its Report / Don't Report buttons (N_Menu >
# MenuItemList, y -459) laid out just below it; the Quest List and the Tutorials have theirs under a Right anchor beside a list. v23's 180 up move
# suits the list screens but left an empty band between the turn-in window and its buttons. An L_Info whose parent's name starts with Root now keeps its 16:9 place
# (unscaled, no further rule: cave 0x5d3984 before v23's move at 0x5d7988), and so does the window's frame (Wdw, 1014x882 at y 452 under RootPane,
# which v4's edge rule moved 180 up: a top-level Wdw about 1014 wide, caves 0x5e7684 and 0x5ec244 at the edge move itself, 0x58e464,
# which three rule paths reach, so no frame of the opening slips past it; the Base Menu's Wdw is 520 wide).
# The whole window then sits where 16:9 has it, with the buttons right under it. Checked on the Nova at the Behelda Axes turn-in.
# v34: the frame is now told by its type (Window pane vtable) and layout place (y 452), not its name or width, which the game had not set yet
# on the first layout pass of some openings (a heap dump showed the frame at y 632 = 452 + 180, contents in place). v33 used y alone: on some openings the width was not 1014 yet when the frame was first
# laid out, so it took the edge move and kept it (the frame 180 above the contents, an empty band at its bottom).
# v29: the L_Info test is now "parent named Right*" (the Quest List and the Tutorials) instead of "parent named Root*": on some openings (after
# Don't Report and talking again) the quest window's L_Info had another parent name, took v23's move and its contents sat 180 above the frame.
_UI_V28 = [
    (0x005d3984, '00000000', '2c5940f9', 'v28: ldr x12, [x9, #0xb0] (parent name; x9 is the parent on the overlay path)'),
    (0x005d3988, '00000000', '4a2a8d52', 'v29: w10 = "Righ"'),
    (0x005d398c, '00000000', 'ea0cad72', 'v29: movk w10, #0x6867, lsl #16'),
    (0x005d3990, '00000000', '9f010a6b', 'v29: cmp w12, w10'),
    (0x005d3994, '00000000', '0157dd54', 'v29: b.ne #0x58e474 (L_Info not under a Right anchor, e.g. the quest window: in place, not stretched)'),
    (0x005d3998, '00000000', 'fc0f0014', 'v29: b #0x5d7988 (L_Info beside a list, under Right: v23\'s move up by the shape shift)'),
    (0x005e7684, '00000000', '0a0040f9', 'v34: the pane vtable (from the edge move at 0x58e464, which every path to it passes)'),
    (0x005e7688, '00000000', '0dcf00f0', 'v34: x13 = the ui2d Window pane vtable (main+0x1fca0a0)'),
    (0x005e768c, '00000000', 'ad810291', 'v34: add x13, x13, #0xa0'),
    (0x005e7690, '00000000', '5f010deb', 'v34: cmp x10, x13'),
    (0x005e7694, '00000000', 'e15d0254', 'v34: b.ne 0x5ec250 (not a window: the move)'),
    (0x005e7698, '00000000', '0a6c4079', 'v34: ldrh w10, [x0, #0x36] (top half of its layout y)'),
    (0x005e769c, '00000000', 'ea120014', 'v34: b 0x5ec244'),
    (0x005ec244, '00000000', '4a114051', 'v34: sub w10, w10, #0x4000'),
    (0x005ec248, '00000000', '5f890f71', 'v34: cmp w10, #0x3e2 (y 452 to 454: QuestTalk Wdw, the only window there)'),
    (0x005ec24c, '00000000', '4011d154', 'v34: b.eq 0x58e474 (the turn-in window frame stays in place)'),
    (0x005ec250, '00000000', '3342211e', 'v34: fneg s19, s17 (the move, as before)'),
    (0x005ec254, '00000000', '8588fe17', 'v34: b 0x58e468'),
]

# v32 (replaces v30 and v31): the quest window's contents could come out 4/3 tall and 180 too high on an opening (now and then on the Nova,
# never on the PC). Heap dumps of that state (DM_CTL memdump) showed L_Info with global y scale 4/3 and N_Body at 4/3 x (396 + 180): the overlay
# stretch and the edge move, which the L_Info name checks block, so a layout pass ran while the part was built and before it had that name
# (v31's "RootPane with a parent" test did not catch it either); the game then keeps those matrices until the window is rebuilt. The checks now
# use the pane's type (its vtable: the ui2d Parts pane, main+0x1fc9398) and size, which are set when the pane is made:
# - a Parts pane is never stretched by the overlay rule (cave 0x60ee84 at the stretch, 0x5a3c8c; the big parts the rule met are all exempt
#   by name already: L_List, L_EquipList*, L_UnitInfo, L_Info);
# - nothing below a Parts pane at least 1080 tall and under 1896 wide (the quest window, Quest List and Tutorials' L_Info) gets a rule, and
#   nothing below a RootPane that has a parent (caves 0x5a2b44, 0x5fbb64, 0x6037c4, 0x609a64, 0x60bb84, 0x60c8e4, walking pane +0x18 parents).
# L_Info itself keeps its own treatment by name (v23 / v29 move up under a Right anchor).
_UI_V30 = [
    (0x005a2b44, '00000000', 'ec0300aa', 'v32: x12 = the pane (walk the pane and its ancestors)'),
    (0x005a2b48, '00000000', '2ed100f0', 'v32: x14 = the ui2d Parts pane vtable (main+0x1fc9398)'),
    (0x005a2b4c, '00000000', 'ce610e91', 'v32: add x14, x14, #0x398'),
    (0x005a2b50, '00000000', '1f2003d5', 'v32: nop '),
    (0x005a2b54, '00000000', '4fea8dd2', 'v32: x15 = "RootPane"'),
    (0x005a2b58, '00000000', 'ef8daef2', 'v32: movk x15, #0x746f, lsl #16'),
    (0x005a2b5c, '00000000', '02640114', 'v32: b #0x5fbb64'),
    (0x005fbb64, '00000000', '0f2accf2', 'v32: movk x15, #0x6150, lsl #32'),
    (0x005fbb68, '00000000', 'cfadecf2', 'v32: movk x15, #0x656e, lsl #48'),
    (0x005fbb6c, '00000000', '8d5940f9', 'v32: loop: x13 = name'),
    (0x005fbb70, '00000000', 'bf010feb', 'v32: cmp x13, x15'),
    (0x005fbb74, '00000000', '80f70654', 'v32: b.eq 0x609a64 (a RootPane: has it a parent?)'),
    (0x005fbb78, '00000000', '131f0014', 'v32: b #0x6037c4'),
    (0x006037c4, '00000000', '9f0100eb', 'v32: the pane itself is not tested as a big part'),
    (0x006037c8, '00000000', '60000054', 'v32: b.eq #0x6037d4'),
    (0x006037cc, '00000000', 'ee200014', 'v32: b 0x60bb84 (a big part above?)'),
    (0x006037d0, '00000000', '1f2003d5', 'v32: nop '),
    (0x006037d4, '00000000', '8c0d40f9', 'v32: next: its parent'),
    (0x006037d8, '00000000', '6c5bc1b4', 'v32: cbz x12, 0x586344 (top reached: the rules as before)'),
    (0x006037dc, '00000000', 'e4e0ff17', 'v32: b #0x5fbb6c'),
    (0x00609a64, '00000000', '8a0d40f9', 'v32: the RootPane\'s parent'),
    (0x00609a68, '00000000', '6a50c2b5', 'v32: cbnz x10, 0x58e474 (a RootPane with a parent is a part being built: no rule)'),
    (0x00609a6c, '00000000', '56e7ff17', 'v32: b #0x6037c4'),
    (0x0060bb84, '00000000', '8a0140f9', 'v32: ancestor vtable'),
    (0x0060bb88, '00000000', '5f010eeb', 'v32: cmp x10, x14'),
    (0x0060bb8c, '00000000', '41e2fb54', 'v32: b.ne 0x6037d4 (not a part)'),
    (0x0060bb90, '00000000', '8d5540b9', 'v32: its height'),
    (0x0060bb94, '00000000', 'ea90a852', 'v32: mov w10, #0x44870000 (1080.0)'),
    (0x0060bb98, '00000000', 'bf010a6b', 'v32: cmp w13, w10'),
    (0x0060bb9c, '00000000', '52030014', 'v32: b #0x60c8e4'),
    (0x0060c8e4, '00000000', '8377fb54', 'v32: b.lo 0x6037d4 (under 1080 tall)'),
    (0x0060c8e8, '00000000', '8d5140b9', 'v32: its width'),
    (0x0060c8ec, '00000000', 'aa9da852', 'v32: mov w10, #0x44ed0000 (1896.0)'),
    (0x0060c8f0, '00000000', 'bf010a6b', 'v32: cmp w13, w10'),
    (0x0060c8f4, '00000000', '0277fb54', 'v32: b.hs 0x6037d4 (full width, e.g. L_UnitInfo 3400)'),
    (0x0060c8f8, '00000000', 'df06fe17', 'v32: b 0x58e474 (inside a big panel part, e.g. L_Info 1634x1096: no rule)'),
    (0x0060ee84, '00000000', '0d0040f9', 'v32: the pane vtable (from the overlay stretch, 0x5a3c8c)'),
    (0x0060ee88, '00000000', 'cecd00f0', 'v32: x14 = the Parts pane vtable (main+0x1fc9398)'),
    (0x0060ee8c, '00000000', 'ce610e91', 'v32: add x14, x14, #0x398'),
    (0x0060ee90, '00000000', 'bf010eeb', 'v32: cmp x13, x14'),
    (0x0060ee94, '00000000', 'c060c054', 'v32: b.eq 0x58faac (a Parts pane is never stretched; the other rules as before)'),
    (0x0060ee98, '00000000', '6dc0fd17', 'v32: b 0x57f04c (the stretch)'),
]

# v37: UI placed on 3D positions, at the game's own world-to-screen helper. main+0xa7f080 (a leaf: the point through view and projection, divided by w, then
# x * 960 + 960, y * -540 + 540 in 1920x1080 pixels) is called from 34 places, among them the battle map's unit icons (game::map::MapDrawer::DrawMap, the
# OnMap_IconFactor / N_IconHold / L_IconPin panes) and the travel map's spot names (Spot_%s); its callers turn the pixels into layout units (x - 960,
# 540 - y). The 4:3 layout is 1440 high squeezed into the frame, so with the 16:9 half-height the icons and names sat 3/4 as far from the centre as their
# units and spots. v25 changed a copy of the same math inlined in the lens flare pass (main+0xb81aa0, its one caller is
# gfxa::MainPassImageProcess::SetupLensFlareSystemPass), not this helper. The y half-height is now 960 x the camera's height / width (the Screen shape
# cam word: 720 at 4:3, 540 at 16:9), the centre stays 540 (cave 0xa7f4a8). Two on-screen tests that then cut the bands the 4:3 screen adds above and
# below take the same shape: the battle map's per-unit |y| < 540 (0x80edb4, cave 0xa60804) and the spot name's 0..1080 box (0x156bf24, its y mapped back
# for the test only, caves 0xa62428, 0xa6c504).
_UI_V37 = [
    (0x00a7f144, '0101271e', 'd9000014', 'v37: b 0xa7f4a8 (world-to-screen y: half-height from the shape)'),
    (0x00a7f4a8, '00000000', '0101271e', 'v37: fmov s1, w8 (540, the centre)'),
    (0x00a7f4ac, '00000000', '505f691c', 'v37: ldr s16, cam (the camera height / width: 0.75 at 4:3)'),
    (0x00a7f4b0, '00000000', '100a231e', 'v37: fmul s16, s16, s3 (x 960: the y half-height, 720 at 4:3)'),
    (0x00a7f4b4, '00000000', '420c031f', 'v37: fmadd s2, s2, s3, s3 (x, moved)'),
    (0x00a7f4b8, '00000000', '0104101f', 'v37: fmadd s1, s0, s16, s1 (y)'),
    (0x00a7f4bc, '00000000', '25ffff17', 'v37: b 0xa7f150'),
    (0x0080edb4, '0101271e', '94460914', 'v37: b 0xa60804 (battle map: on-screen test y bound from the shape)'),
    (0x00a60804, '00000000', '83c4781c', 'v37: ldr s3, cam'),
    (0x00a60808, '00000000', '2108231e', 'v37: fmul s1, s1, s3 (960 x cam: 720 at 4:3)'),
    (0x00a6080c, '00000000', '6bb9f617', 'v37: b 0x80edb8'),
    (0x0156bf24, '03040c5e', '41d9d317', 'v37: b 0xa62428 (world map spot label: on-screen test y from the shape)'),
    (0x00a62428, '00000000', '03040c5e', 'v37: mov s3, v0.s[1] (the label y, moved)'),
    (0x00a6242c, '00000000', '46e3771c', 'v37: ldr s6, cam'),
    (0x00a62430, '00000000', '07502c1e', 'v37: fmov s7, #0.5625 (16:9 height / width)'),
    (0x00a62434, '00000000', 'e618261e', 'v37: fdiv s6, s7, s6 (k = 0.5625 / cam: 0.75 at 4:3)'),
    (0x00a62438, '00000000', 'e880a852', 'v37: mov w8, #0x44070000 (540.0)'),
    (0x00a6243c, '00000000', '32280014', 'v37: b 0xa6c504'),
    (0x00a6c504, '00000000', '0701271e', 'v37: fmov s7, w8'),
    (0x00a6c508, '00000000', '6338271e', 'v37: fsub s3, s3, s7'),
    (0x00a6c50c, '00000000', '631c061f', 'v37: fmadd s3, s3, s6, s7 (y for the test: 540 + (y - 540) x k)'),
    (0x00a6c510, '00000000', '089ea852', 'v37: mov w8, #0x44f00000 (1920.0, as the code after expects)'),
    (0x00a6c514, '00000000', '85fe2b14', 'v37: b 0x156bf28'),
]

# v38: UI that the game places on world points, the rest of it (after v37).
# - The edge rule (v11) moved world-anchored panes 180 toward the nearer edge once they were 120 or more from the middle, so they sat off their point
#   and jumped by 180 when the camera or map crossed that line. Children of the containers the game fills with such panes now keep their place: N_Spot
#   (travel map spot names, Gmap_UI), N_AccessPoint (Dagsion NPC name tags, Hub_UI), N_Impassable / N_Pin / N_UnitAll / N_Ripples / N_Cursor* (World Map
#   overlay, Gmap_UI_MapInfo_Pin; N_Status is kept by v16). That overlay's N_Body, which the game moves with the map pan, keeps its place too; it is told
#   from Common_Schedule's N_Body (the only other top-level one) by its first child, N_Temp. Chained after v27's L_Info check (caves from 0x4ac4e8).
#   Travel map army markers (Gmap_UI N_Unit > L_Unit00.., part Gmap_UI_Type with the green/red status square) keep their place as well: the game
#   zeroes N_Unit's translate at load (0x19d6c74; its (30,30) becomes a world offset, 0x229d910 x 0.2) and places each L_UnitNN on the helper's pixel
#   (0x1689930), so the edge rule took them; the test (parent exactly N_Unit, pane L_Unit plus two digits) is entered from the N_Body test (0x4c6808).
#   The army command menu (Gmap_UI N_Command > L_Command) the same: the game zeroes N_Command (0x17f2cec), keeps its (-30,30) as a world offset and
#   places L_Command on the helper's pixel (0xa1a5a0); test: parent exactly N_Command, pane exactly L_Command, entered from the N_Unit test (0x4cf098).
# - Dagsion NPC name tags (game::hub::Popup2D, main+0x1669020) take their pixel from the hub's own copy of the world-to-screen math (main+0xd93840,
#   16:9 half-height 540, also used by the hub's point-in-box test main+0xd94170, so it stays): the tag's layout y (540 - y) is scaled by top / 540
#   (top = 960 x cam, the Screen shape word: 720 at 4:3) at 0x1669a38 (cave 0x1596f08).
# - On-screen tests in pixels against the 16:9 band (y in 0..1080, or -100..1180) after the v37 helper: the y under test is taken back to 16:9
#   pixels, (y - 540) x 540 / top + 540, and the game's own test runs on it, so the 4:3 bands above and below count as on screen. Travel map: spot
#   effects (Gmap_Spot_Start 0x13503d8, Gmap_Spot_Crash 0x14fcfc4), route arrows (0x156df4c, 0x156e68c, 0x156f8b4, 0x13835a4), the destination
#   marker (0x156c118) and the encounter telop (0x1575628). s7 and s16 are scratch the helper already clobbers; the y register keeps its value.
# - Name tests: ui2d writes a pane name up to its NUL and never clears the rest of the 24-byte field (Pane ctor 0x58c960, SetName 0x58d200), so a
#   test may read only the name and its NUL. The 8-byte tests for the shorter names (parent N_Spot, N_Pin, N_Unit; pane N_Body; first child N_Temp) also
#   read the stale byte(s) after the NUL, so on the device they could fail and the edge rule moved those panes after all; they now compare
#   `cmp x10, xN, lsl #(64 - 8 x (length + 1))` against the name and NUL shifted the same way.
# - Travel map roads (0x156d680): the road pass draws only the roads of spots whose helper pixel is in -50..1970 x -50..1130 (0x156d860) and tests
#   road samples 0..9 against 0..1080 (0x156f37c..0x156f51c, 0x156ffbc, 0x1570a98; samples 10..21 go through 0x13834b0 above). After v37 the 4:3 picture
#   spans y -180..1260, so roads between spots in the outer bands were not drawn. The y under test is taken to 16:9 pixels in place,
#   (y - 540) / top x 540 + 540 (s7, s16 and w8 scratch), and the game's own test runs on it.
# - The same NUL rule for the older tests that read past a name: v23's pane exactly L_Info (0x5d7de4, cave 0x5d6944), v27's parent exactly
#   L_Info (0x5d2ca8, cave 0x5d8084) now compare only the name and its NUL (v24's N_Pos test is v35's height test).
# - Travel map plate edge fade (0x16924a0, Gmap_Spot plates): the alpha falls with |540 - y| / 540, the 16:9 half-height, so after v37 the plates
#   faded against the 16:9 edges and sat at the floor in the 4:3 bands; it now divides by top (0x1692cc8, cave 0x1680f54), as 16:9 at the same camera.
_UI_V38 = [
    (0x01596f08, '00000000', '6238221e', 'v38: fsub s2, s3, s2'),
    (0x01596f0c, '00000000', 'e3f87b1c', 'v38: ldr s3, #0x168ee28'),
    (0x01596f10, '00000000', '4208231e', 'v38: fmul s2, s2, s3'),
    (0x01596f14, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x01596f18, '00000000', '0301271e', 'v38: fmov s3, w8'),
    (0x01596f1c, '00000000', 'a2000014', 'v38: b #0x15971a4 (hub tag y = (540 - y) x top / 540 (next cave))'),
    (0x015971a4, '00000000', '4218231e', 'v38: fdiv s2, s2, s3'),
    (0x015971a8, '00000000', '254a0314', 'v38: b #0x1669a3c'),
    (0x01669a38, '6238221e', '34b5fc17', 'v38: b #0x1596f08 (b to the hub tag y scale (Popup2D, from the hub copy of the world-to-screen math))'),
    (0x004ac4e8, '00000000', '6fde0014', 'v38: b #0x4e3ea4 (parent N_Spot: name and NUL only)'),
    (0x004ac4ec, '00000000', '6a0aaef2', 'v38: movk x10, #0x7053, lsl #16'),
    (0x004ac4f0, '00000000', 'ea8dcef2', 'v38: movk x10, #0x746f, lsl #32'),
    (0x004ac4f4, '00000000', '9f010aeb', 'v38: cmp x12, x10'),
    (0x004ac4f8, '00000000', 'e0fb7054', 'v38: b.eq #0x58e474'),
    (0x004ac4fc, '00000000', 'aa130014', 'v38: b #0x4b13a4 (world-anchored containers keep their place (next cave))'),
    (0x004b13a4, '00000000', 'cae98bd2', 'v38: mov x10, #0x5f4e'),
    (0x004b13a8, '00000000', '2a68acf2', 'v38: movk x10, #0x6341, lsl #16'),
    (0x004b13ac, '00000000', '6aacccf2', 'v38: movk x10, #0x6563, lsl #32'),
    (0x004b13b0, '00000000', '6a6eeef2', 'v38: movk x10, #0x7373, lsl #48'),
    (0x004b13b4, '00000000', '9f010aeb', 'v38: cmp x12, x10'),
    (0x004b13b8, '00000000', 'e0856e54', 'v38: b.eq #0x58e474'),
    (0x004b13bc, '00000000', '6a110014', 'v38: b #0x4b5964 (world-anchored containers keep their place (next cave))'),
    (0x004b5964, '00000000', 'cae98bd2', 'v38: mov x10, #0x5f4e'),
    (0x004b5968, '00000000', '2aa9adf2', 'v38: movk x10, #0x6d49, lsl #16'),
    (0x004b596c, '00000000', '0a2eccf2', 'v38: movk x10, #0x6170, lsl #32'),
    (0x004b5970, '00000000', '6a6eeef2', 'v38: movk x10, #0x7373, lsl #48'),
    (0x004b5974, '00000000', '9f010aeb', 'v38: cmp x12, x10'),
    (0x004b5978, '00000000', 'e0576c54', 'v38: b.eq #0x58e474'),
    (0x004b597c, '00000000', '120d0014', 'v38: b #0x4b8dc4 (world-anchored containers keep their place (next cave))'),
    (0x004b8dc4, '00000000', 'f8d50014', 'v38: b #0x4ee5a4 (parent N_Pin: name and NUL only)'),
    (0x004b8dc8, '00000000', '0a2aadf2', 'v38: movk x10, #0x6950, lsl #16'),
    (0x004b8dcc, '00000000', 'ca0dc0f2', 'v38: movk x10, #0x6e, lsl #32'),
    (0x004b8dd0, '00000000', '9f010aeb', 'v38: cmp x12, x10'),
    (0x004b8dd4, '00000000', '00b56a54', 'v38: b.eq #0x58e474'),
    (0x004b8dd8, '00000000', 'cae98bd2', 'v38: mov x10, #0x5f4e'),
    (0x004b8ddc, '00000000', '92030014', 'v38: b #0x4b9c24 (world-anchored containers keep their place (next cave))'),
    (0x004b9c24, '00000000', 'aacaadf2', 'v38: movk x10, #0x6e55, lsl #16'),
    (0x004b9c28, '00000000', '2a8dcef2', 'v38: movk x10, #0x7469, lsl #32'),
    (0x004b9c2c, '00000000', '2a88edf2', 'v38: movk x10, #0x6c41, lsl #48'),
    (0x004b9c30, '00000000', '9f010aeb', 'v38: cmp x12, x10'),
    (0x004b9c34, '00000000', '00426a54', 'v38: b.eq #0x58e474'),
    (0x004b9c38, '00000000', 'cae98bd2', 'v38: mov x10, #0x5f4e'),
    (0x004b9c3c, '00000000', 'f30d0014', 'v38: b #0x4bd408 (world-anchored containers keep their place (next cave))'),
    (0x004bd408, '00000000', '4a2aadf2', 'v38: movk x10, #0x6952, lsl #16'),
    (0x004bd40c, '00000000', '0a0ecef2', 'v38: movk x10, #0x7070, lsl #32'),
    (0x004bd410, '00000000', '8aadecf2', 'v38: movk x10, #0x656c, lsl #48'),
    (0x004bd414, '00000000', '9f010aeb', 'v38: cmp x12, x10'),
    (0x004bd418, '00000000', 'e0826854', 'v38: b.eq #0x58e474'),
    (0x004bd41c, '00000000', 'a3150014', 'v38: b #0x4c2aa8 (world-anchored containers keep their place (next cave))'),
    (0x004c2aa8, '00000000', 'cae98bd2', 'v38: mov x10, #0x5f4e'),
    (0x004c2aac, '00000000', '6aa8aef2', 'v38: movk x10, #0x7543, lsl #16'),
    (0x004c2ab0, '00000000', '4a6ecef2', 'v38: movk x10, #0x7372, lsl #32'),
    (0x004c2ab4, '00000000', 'ea4deef2', 'v38: movk x10, #0x726f, lsl #48'),
    (0x004c2ab8, '00000000', '9f010aeb', 'v38: cmp x12, x10'),
    (0x004c2abc, '00000000', 'ab0e0014', 'v38: b #0x4c6568 (world-anchored containers keep their place (next cave))'),
    (0x004c6568, '00000000', '60f86354', 'v38: b.eq #0x58e474'),
    (0x004c656c, '00000000', 'eea50014', 'v38: b #0x4efd24 (pane N_Body: name and NUL only)'),
    (0x004c6570, '00000000', '4ae8adf2', 'v38: movk x10, #0x6f42, lsl #16'),
    (0x004c6574, '00000000', '8a2ccff2', 'v38: movk x10, #0x7964, lsl #32'),
    (0x004c6578, '00000000', '7f010aeb', 'v38: cmp x11, x10'),
    (0x004c657c, '00000000', 'a3000014', 'v38: b #0x4c6808 (world-anchored containers keep their place (next cave))'),
    (0x004c6808, '00000000', '01440454', 'v38: b.ne #0x4cf088 (the N_Unit test; was b.ne #0x5a6868)'),
    (0x004c680c, '00000000', '0d1040f9', 'v38: ldr x13, [x0, #0x20]'),
    (0x004c6810, '00000000', '0a800091', 'v38: add x10, x0, #0x20'),
    (0x004c6814, '00000000', 'bf010aeb', 'v38: cmp x13, x10'),
    (0x004c6818, '00000000', '80027054', 'v38: b.eq #0x5a6868'),
    (0x004c681c, '00000000', '63010014', 'v38: b #0x4c6da8 (world-anchored containers keep their place (next cave))'),
    (0x004c6da8, '00000000', 'ad5540f9', 'v38: ldr x13, [x13, #0xa8]'),
    (0x004c6dac, '00000000', '56b30014', 'v38: b #0x4f3b04 (first child N_Temp: name and NUL only)'),
    (0x004c6db0, '00000000', '8aaaacf2', 'v38: movk x10, #0x6554, lsl #16'),
    (0x004c6db4, '00000000', 'aa0dcef2', 'v38: movk x10, #0x706d, lsl #32'),
    (0x004c6db8, '00000000', 'bf010aeb', 'v38: cmp x13, x10'),
    (0x004c6dbc, '00000000', '33040014', 'v38: b #0x4c7e88 (world-anchored containers keep their place (next cave))'),
    (0x004c7e88, '00000000', '602f6354', 'v38: b.eq #0x58e474'),
    (0x004c7e8c, '00000000', '777a0314', 'v38: b #0x5a6868'),
    (0x004cf088, '00000000', 'b7960014', 'v38: b #0x4f4b64 (parent N_Unit: name and NUL only)'),
    (0x004cf08c, '00000000', 'aacaadf2', 'v38: movk x10, #0x6e55, lsl #16'),
    (0x004cf090, '00000000', '2a8dcef2', 'v38: movk x10, #0x7469, lsl #32'),
    (0x004cf094, '00000000', '9f010aeb', 'v38: cmp x12, x10'),
    (0x004cf098, '00000000', '81870354', 'v38: b.ne #0x4d6188 (the N_Command test; was b.ne #0x5a6868)'),
    (0x004cf09c, '00000000', 'e3080014', 'v38: b #0x4d1428 (travel map army markers keep their place (next cave))'),
    (0x004d1428, '00000000', '6dbd4092', 'v38: and x13, x11, #0xffffffffffff'),
    (0x004d142c, '00000000', '8ae98bd2', 'v38: mov x10, #0x5f4c'),
    (0x004d1430, '00000000', 'aacaadf2', 'v38: movk x10, #0x6e55, lsl #16'),
    (0x004d1434, '00000000', '2a8dcef2', 'v38: movk x10, #0x7469, lsl #32'),
    (0x004d1438, '00000000', 'bf010aeb', 'v38: cmp x13, x10'),
    (0x004d143c, '00000000', '4b000014', 'v38: b #0x4d1568 (travel map army markers keep their place (next cave))'),
    (0x004d1568, '00000000', '01986a54', 'v38: b.ne #0x5a6868'),
    (0x004d156c, '00000000', '6dfd70d3', 'v38: lsr x13, x11, #0x30'),
    (0x004d1570, '00000000', 'adcd0412', 'v38: and w13, w13, #0xf0f0f0f0'),
    (0x004d1574, '00000000', '0a068652', 'v38: mov w10, #0x3030'),
    (0x004d1578, '00000000', 'bf010a6b', 'v38: cmp w13, w10'),
    (0x004d157c, '00000000', 'eb100014', 'v38: b #0x4d5928 (travel map army markers keep their place (next cave))'),
    (0x004d5928, '00000000', '605a5c54', 'v38: b.eq #0x58e474'),
    (0x004d592c, '00000000', 'cf430314', 'v38: b #0x5a6868'),
    (0x004d6188, '00000000', 'cae98bd2', 'v38: mov x10, #0x5f4e'),
    (0x004d618c, '00000000', '6ae8adf2', 'v38: movk x10, #0x6f43, lsl #16'),
    (0x004d6190, '00000000', 'aaadcdf2', 'v38: movk x10, #0x6d6d, lsl #32'),
    (0x004d6194, '00000000', '2accedf2', 'v38: movk x10, #0x6e61, lsl #48'),
    (0x004d6198, '00000000', '9f010aeb', 'v38: cmp x12, x10'),
    (0x004d619c, '00000000', '62030014', 'v38: b #0x4d6f24 (travel map army command menu keeps its place (next cave))'),
    (0x004d6f24, '00000000', '21ca6754', 'v38: b.ne #0x5a6868'),
    (0x004d6f28, '00000000', '2d714179', 'v38: ldrh w13, [x9, #0xb8]'),
    (0x004d6f2c, '00000000', 'bf910171', 'v38: cmp w13, #0x64'),
    (0x004d6f30, '00000000', 'c1c96754', 'v38: b.ne #0x5a6868'),
    (0x004d6f34, '00000000', '8ae98bd2', 'v38: mov x10, #0x5f4c'),
    (0x004d6f38, '00000000', '6ae8adf2', 'v38: movk x10, #0x6f43, lsl #16'),
    (0x004d6f3c, '00000000', '9a110014', 'v38: b #0x4db5a4 (travel map army command menu keeps its place (next cave))'),
    (0x004db5a4, '00000000', 'aaadcdf2', 'v38: movk x10, #0x6d6d, lsl #32'),
    (0x004db5a8, '00000000', '2accedf2', 'v38: movk x10, #0x6e61, lsl #48'),
    (0x004db5ac, '00000000', '7f010aeb', 'v38: cmp x11, x10'),
    (0x004db5b0, '00000000', 'c1956554', 'v38: b.ne #0x5a6868'),
    (0x004db5b4, '00000000', '0d704179', 'v38: ldrh w13, [x0, #0xb8]'),
    (0x004db5b8, '00000000', 'bf910171', 'v38: cmp w13, #0x64'),
    (0x004db5bc, '00000000', '8b0a0014', 'v38: b #0x4ddfe8 (travel map army command menu keeps its place (next cave))'),
    (0x004ddfe8, '00000000', '60245854', 'v38: b.eq #0x58e474'),
    (0x004ddfec, '00000000', '1f220314', 'v38: b #0x5a6868'),
    (0x01599fe4, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x01599fe8, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x01599fec, '00000000', '0701271e', 'v38: fmov s7, w8'),
    (0x01599ff0, '00000000', '0738271e', 'v38: fsub s7, s0, s7'),
    (0x01599ff4, '00000000', 'b0717a1c', 'v38: ldr s16, #0x168ee28'),
    (0x01599ff8, '00000000', 'e718301e', 'v38: fdiv s7, s7, s16'),
    (0x01599ffc, '00000000', '92050014', 'v38: b #0x159b644 (travel map spot effect (Gmap_Spot_Start) on-screen test (next cave))'),
    (0x0159b644, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x0159b648, '00000000', 'e740101f', 'v38: fmadd s7, s7, s16, s16'),
    (0x0159b64c, '00000000', 'e820201e', 'v38: fcmp s7, #0.0'),
    (0x0159b650, '00000000', '4a000054', 'v38: b.ge #0x159b658'),
    (0x0159b654, '00000000', '55d3f617', 'v38: b #0x13503a8'),
    (0x0159b658, '00000000', 'e890a852', 'v38: mov w8, #0x44870000'),
    (0x0159b65c, '00000000', 'fa040014', 'v38: b #0x159ca44 (travel map spot effect (Gmap_Spot_Start) on-screen test (next cave))'),
    (0x0159ca44, '00000000', '0101271e', 'v38: fmov s1, w8'),
    (0x0159ca48, '00000000', 'e020211e', 'v38: fcmp s7, s1'),
    (0x0159ca4c, '00000000', '49000054', 'v38: b.ls #0x159ca54'),
    (0x0159ca50, '00000000', '56cef617', 'v38: b #0x13503a8'),
    (0x0159ca54, '00000000', '68cef617', 'v38: b #0x13503f4'),
    (0x013503d8, '00040c5e', '03270914', 'v38: b #0x1599fe4 (travel map spot effect (Gmap_Spot_Start) on-screen test: b to the test-space y)'),
    (0x0159db24, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x0159db28, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x0159db2c, '00000000', '0701271e', 'v38: fmov s7, w8'),
    (0x0159db30, '00000000', '0738271e', 'v38: fsub s7, s0, s7'),
    (0x0159db34, '00000000', 'b097781c', 'v38: ldr s16, #0x168ee28'),
    (0x0159db38, '00000000', 'e718301e', 'v38: fdiv s7, s7, s16'),
    (0x0159db3c, '00000000', 'aa030014', 'v38: b #0x159e9e4 (travel map spot effect (Gmap_Spot_Crash) on-screen test (next cave))'),
    (0x0159e9e4, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x0159e9e8, '00000000', 'e740101f', 'v38: fmadd s7, s7, s16, s16'),
    (0x0159e9ec, '00000000', 'e890a852', 'v38: mov w8, #0x44870000'),
    (0x0159e9f0, '00000000', '0101271e', 'v38: fmov s1, w8'),
    (0x0159e9f4, '00000000', 'e820201e', 'v38: fcmp s7, #0.0'),
    (0x0159e9f8, '00000000', 'e2a4211e', 'v38: fccmp s7, s1, #2, ge'),
    (0x0159e9fc, '00000000', '92000014', 'v38: b #0x159ec44 (travel map spot effect (Gmap_Spot_Crash) on-screen test (next cave))'),
    (0x0159ec44, '00000000', '49000054', 'v38: b.ls #0x159ec4c'),
    (0x0159ec48, '00000000', 'a678fd17', 'v38: b #0x14fcee0'),
    (0x0159ec4c, '00000000', 'e478fd17', 'v38: b #0x14fcfdc'),
    (0x014fcfc4, '00040c5e', 'd8820214', 'v38: b #0x159db24 (travel map spot effect (Gmap_Spot_Crash) on-screen test: b to the test-space y)'),
    (0x0159efa8, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x0159efac, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x0159efb0, '00000000', '0701271e', 'v38: fmov s7, w8'),
    (0x0159efb4, '00000000', '0738271e', 'v38: fsub s7, s0, s7'),
    (0x0159efb8, '00000000', '90f3771c', 'v38: ldr s16, #0x168ee28'),
    (0x0159efbc, '00000000', '4b020014', 'v38: b #0x159f8e8 (travel map route arrow on-screen test (next cave))'),
    (0x0159f8e8, '00000000', 'e718301e', 'v38: fdiv s7, s7, s16'),
    (0x0159f8ec, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x0159f8f0, '00000000', 'e740101f', 'v38: fmadd s7, s7, s16, s16'),
    (0x0159f8f4, '00000000', 'e820201e', 'v38: fcmp s7, #0.0'),
    (0x0159f8f8, '00000000', '8b160014', 'v38: b #0x15a5324 (travel map route arrow on-screen test (next cave))'),
    (0x015a5324, '00000000', '4a000054', 'v38: b.ge #0x15a532c'),
    (0x015a5328, '00000000', 'd622ff17', 'v38: b #0x156de80'),
    (0x015a532c, '00000000', 'e890a852', 'v38: mov w8, #0x44870000'),
    (0x015a5330, '00000000', '0101271e', 'v38: fmov s1, w8'),
    (0x015a5334, '00000000', 'e020211e', 'v38: fcmp s7, s1'),
    (0x015a5338, '00000000', '93090014', 'v38: b #0x15a7984 (travel map route arrow on-screen test (next cave))'),
    (0x015a7984, '00000000', '49000054', 'v38: b.ls #0x15a798c'),
    (0x015a7988, '00000000', '3e19ff17', 'v38: b #0x156de80'),
    (0x015a798c, '00000000', '7719ff17', 'v38: b #0x156df68'),
    (0x0156df4c, '00040c5e', '17c40014', 'v38: b #0x159efa8 (travel map route arrow on-screen test: b to the test-space y)'),
    (0x015b2304, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x015b2308, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x015b230c, '00000000', '0701271e', 'v38: fmov s7, w8'),
    (0x015b2310, '00000000', '0738271e', 'v38: fsub s7, s0, s7'),
    (0x015b2314, '00000000', 'b0586e1c', 'v38: ldr s16, #0x168ee28'),
    (0x015b2318, '00000000', 'e718301e', 'v38: fdiv s7, s7, s16'),
    (0x015b231c, '00000000', '830e0014', 'v38: b #0x15b5d28 (travel map route arrow on-screen test (next cave))'),
    (0x015b5d28, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x015b5d2c, '00000000', 'e740101f', 'v38: fmadd s7, s7, s16, s16'),
    (0x015b5d30, '00000000', 'e820201e', 'v38: fcmp s7, #0.0'),
    (0x015b5d34, '00000000', '4a000054', 'v38: b.ge #0x15b5d3c'),
    (0x015b5d38, '00000000', '22e2fe17', 'v38: b #0x156e5c0'),
    (0x015b5d3c, '00000000', '82020014', 'v38: b #0x15b6744 (travel map route arrow on-screen test (next cave))'),
    (0x015b6744, '00000000', 'e890a852', 'v38: mov w8, #0x44870000'),
    (0x015b6748, '00000000', '0101271e', 'v38: fmov s1, w8'),
    (0x015b674c, '00000000', 'e020211e', 'v38: fcmp s7, s1'),
    (0x015b6750, '00000000', '49000054', 'v38: b.ls #0x15b6758'),
    (0x015b6754, '00000000', '9bdffe17', 'v38: b #0x156e5c0'),
    (0x015b6758, '00000000', 'd4dffe17', 'v38: b #0x156e6a8'),
    (0x0156e68c, '00040c5e', '1e0f0114', 'v38: b #0x15b2304 (travel map route arrow on-screen test: b to the test-space y)'),
    (0x015b86c4, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x015b86c8, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x015b86cc, '00000000', '0701271e', 'v38: fmov s7, w8'),
    (0x015b86d0, '00000000', '0738271e', 'v38: fsub s7, s0, s7'),
    (0x015b86d4, '00000000', 'b03a6b1c', 'v38: ldr s16, #0x168ee28'),
    (0x015b86d8, '00000000', 'e718301e', 'v38: fdiv s7, s7, s16'),
    (0x015b86dc, '00000000', '33050014', 'v38: b #0x15b9ba8 (travel map route arrow on-screen test (next cave))'),
    (0x015b9ba8, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x015b9bac, '00000000', 'e740101f', 'v38: fmadd s7, s7, s16, s16'),
    (0x015b9bb0, '00000000', 'e820201e', 'v38: fcmp s7, #0.0'),
    (0x015b9bb4, '00000000', '4a000054', 'v38: b.ge #0x15b9bbc'),
    (0x015b9bb8, '00000000', '0bd7fe17', 'v38: b #0x156f7e4'),
    (0x015b9bbc, '00000000', 'b3090014', 'v38: b #0x15bc288 (travel map route arrow on-screen test (next cave))'),
    (0x015bc288, '00000000', 'e890a852', 'v38: mov w8, #0x44870000'),
    (0x015bc28c, '00000000', '0101271e', 'v38: fmov s1, w8'),
    (0x015bc290, '00000000', 'e020211e', 'v38: fcmp s7, s1'),
    (0x015bc294, '00000000', '49000054', 'v38: b.ls #0x15bc29c'),
    (0x015bc298, '00000000', '53cdfe17', 'v38: b #0x156f7e4'),
    (0x015bc29c, '00000000', '8dcdfe17', 'v38: b #0x156f8d0'),
    (0x0156f8b4, '00040c5e', '84230114', 'v38: b #0x15b86c4 (travel map route arrow on-screen test: b to the test-space y)'),
    (0x015be1e8, '00000000', '01040c5e', 'v38: mov s1, v0.s[1]'),
    (0x015be1ec, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x015be1f0, '00000000', '0701271e', 'v38: fmov s7, w8'),
    (0x015be1f4, '00000000', '2738271e', 'v38: fsub s7, s1, s7'),
    (0x015be1f8, '00000000', '9061681c', 'v38: ldr s16, #0x168ee28'),
    (0x015be1fc, '00000000', 'a3030014', 'v38: b #0x15bf088 (travel map encounter telop on-screen test (next cave))'),
    (0x015bf088, '00000000', 'e718301e', 'v38: fdiv s7, s7, s16'),
    (0x015bf08c, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x015bf090, '00000000', 'e740101f', 'v38: fmadd s7, s7, s16, s16'),
    (0x015bf094, '00000000', 'e820201e', 'v38: fcmp s7, #0.0'),
    (0x015bf098, '00000000', '54020014', 'v38: b #0x15bf9e8 (travel map encounter telop on-screen test (next cave))'),
    (0x015bf9e8, '00000000', '4a000054', 'v38: b.ge #0x15bf9f0'),
    (0x015bf9ec, '00000000', '2ed7fe17', 'v38: b #0x15756a4'),
    (0x015bf9f0, '00000000', 'e890a852', 'v38: mov w8, #0x44870000'),
    (0x015bf9f4, '00000000', '0201271e', 'v38: fmov s2, w8'),
    (0x015bf9f8, '00000000', 'e020221e', 'v38: fcmp s7, s2'),
    (0x015bf9fc, '00000000', '2a090014', 'v38: b #0x15c1ea4 (travel map encounter telop on-screen test (next cave))'),
    (0x015c1ea4, '00000000', '49000054', 'v38: b.ls #0x15c1eac'),
    (0x015c1ea8, '00000000', 'ffcdfe17', 'v38: b #0x15756a4'),
    (0x015c1eac, '00000000', 'e6cdfe17', 'v38: b #0x1575644'),
    (0x01575628, '01040c5e', 'f0220114', 'v38: b #0x15be1e8 (travel map encounter telop on-screen test: b to the test-space y)'),
    (0x015c2984, '00000000', '01040c5e', 'v38: mov s1, v0.s[1]'),
    (0x015c2988, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x015c298c, '00000000', '0701271e', 'v38: fmov s7, w8'),
    (0x015c2990, '00000000', '2738271e', 'v38: fsub s7, s1, s7'),
    (0x015c2994, '00000000', 'b024661c', 'v38: ldr s16, #0x168ee28'),
    (0x015c2998, '00000000', 'e718301e', 'v38: fdiv s7, s7, s16'),
    (0x015c299c, '00000000', 'f2110014', 'v38: b #0x15c7164 (travel map route arrow on-screen test (with margin) (next cave))'),
    (0x015c7164, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x015c7168, '00000000', 'e740101f', 'v38: fmadd s7, s7, s16, s16'),
    (0x015c716c, '00000000', '4020271e', 'v38: fcmp s2, s7'),
    (0x015c7170, '00000000', '49000054', 'v38: b.ls #0x15c7178'),
    (0x015c7174, '00000000', '14f1f617', 'v38: b #0x13835c4'),
    (0x015c7178, '00000000', 'e890a852', 'v38: mov w8, #0x44870000'),
    (0x015c717c, '00000000', '9a180014', 'v38: b #0x15cd3e4 (travel map route arrow on-screen test (with margin) (next cave))'),
    (0x015cd3e4, '00000000', '0001271e', 'v38: fmov s0, w8'),
    (0x015cd3e8, '00000000', '0029201e', 'v38: fadd s0, s8, s0'),
    (0x015cd3ec, '00000000', 'e020201e', 'v38: fcmp s7, s0'),
    (0x015cd3f0, '00000000', 'e0879f1a', 'v38: cset w0, ls'),
    (0x015cd3f4, '00000000', '74d8f617', 'v38: b #0x13835c4'),
    (0x013835a4, '01040c5e', 'f8fc0814', 'v38: b #0x15c2984 (travel map route arrow on-screen test (with margin): b to the test-space y)'),
    (0x015cdc24, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x015cdc28, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x015cdc2c, '00000000', '0701271e', 'v38: fmov s7, w8'),
    (0x015cdc30, '00000000', '0738271e', 'v38: fsub s7, s0, s7'),
    (0x015cdc34, '00000000', 'b08f601c', 'v38: ldr s16, #0x168ee28'),
    (0x015cdc38, '00000000', 'e718301e', 'v38: fdiv s7, s7, s16'),
    (0x015cdc3c, '00000000', 'da010014', 'v38: b #0x15ce3a4 (travel map destination marker on-screen test (-100..1180) (next cave))'),
    (0x015ce3a4, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x015ce3a8, '00000000', 'e740101f', 'v38: fmadd s7, s7, s16, s16'),
    (0x015ce3ac, '00000000', '0859b852', 'v38: mov w8, #-0x3d380000'),
    (0x015ce3b0, '00000000', '0101271e', 'v38: fmov s1, w8'),
    (0x015ce3b4, '00000000', 'e020211e', 'v38: fcmp s7, s1'),
    (0x015ce3b8, '00000000', 'fc0a0014', 'v38: b #0x15d0fa8 (travel map destination marker on-screen test (-100..1180) (next cave))'),
    (0x015d0fa8, '00000000', '4a000054', 'v38: b.ge #0x15d0fb0'),
    (0x015d0fac, '00000000', '856bfe17', 'v38: b #0x156bdc0'),
    (0x015d0fb0, '00000000', '08009052', 'v38: mov w8, #0x8000'),
    (0x015d0fb4, '00000000', '6892a872', 'v38: movk w8, #0x4493, lsl #16'),
    (0x015d0fb8, '00000000', '0101271e', 'v38: fmov s1, w8'),
    (0x015d0fbc, '00000000', '9b030014', 'v38: b #0x15d1e28 (travel map destination marker on-screen test (-100..1180) (next cave))'),
    (0x015d1e28, '00000000', 'e020211e', 'v38: fcmp s7, s1'),
    (0x015d1e2c, '00000000', '49000054', 'v38: b.ls #0x15d1e34'),
    (0x015d1e30, '00000000', 'e467fe17', 'v38: b #0x156bdc0'),
    (0x015d1e34, '00000000', 'c368fe17', 'v38: b #0x156c140'),
    (0x0156c118, '00040c5e', 'c3860114', 'v38: b #0x15cdc24 (travel map destination marker on-screen test (-100..1180): b to the test-space y)'),
    (0x004e3ea4, '00000000', '0ac089d2', 'v38: mov x10, #0x4e00'),
    (0x004e3ea8, '00000000', 'ea6baaf2', 'v38: movk x10, #0x535f, lsl #16'),
    (0x004e3eac, '00000000', '0aeecdf2', 'v38: movk x10, #0x6f70, lsl #32'),
    (0x004e3eb0, '00000000', '8a0ee0f2', 'v38: movk x10, #0x74, lsl #48'),
    (0x004e3eb4, '00000000', '5f210ceb', 'v38: cmp x10, x12, lsl #8'),
    (0x004e3eb8, '00000000', 'e02d5554', 'v38: b.eq #0x58e474'),
    (0x004e3ebc, '00000000', '3a35ff17', 'v38: b #0x4b13a4 (parent N_Spot: name and NUL only)'),
    (0x004ee5a4, '00000000', 'cae9abd2', 'v38: mov x10, #0x5f4e0000'),
    (0x004ee5a8, '00000000', '0a2acdf2', 'v38: movk x10, #0x6950, lsl #32'),
    (0x004ee5ac, '00000000', 'ca0de0f2', 'v38: movk x10, #0x6e, lsl #48'),
    (0x004ee5b0, '00000000', '5f410ceb', 'v38: cmp x10, x12, lsl #16'),
    (0x004ee5b4, '00000000', '00f64f54', 'v38: b.eq #0x58e474'),
    (0x004ee5b8, '00000000', '082aff17', 'v38: b #0x4b8dd8 (parent N_Pin: name and NUL only)'),
    (0x004efd24, '00000000', '0ac089d2', 'v38: mov x10, #0x4e00'),
    (0x004efd28, '00000000', 'ea4ba8f2', 'v38: movk x10, #0x425f, lsl #16'),
    (0x004efd2c, '00000000', 'ea8dccf2', 'v38: movk x10, #0x646f, lsl #32'),
    (0x004efd30, '00000000', '2a0fe0f2', 'v38: movk x10, #0x79, lsl #48'),
    (0x004efd34, '00000000', '5f210beb', 'v38: cmp x10, x11, lsl #8'),
    (0x004efd38, '00000000', 'b45aff17', 'v38: b #0x4c6808 (pane N_Body: name and NUL only)'),
    (0x004f3b04, '00000000', '0ac089d2', 'v38: mov x10, #0x4e00'),
    (0x004f3b08, '00000000', 'ea8baaf2', 'v38: movk x10, #0x545f, lsl #16'),
    (0x004f3b0c, '00000000', 'aaaccdf2', 'v38: movk x10, #0x6d65, lsl #32'),
    (0x004f3b10, '00000000', '0a0ee0f2', 'v38: movk x10, #0x70, lsl #48'),
    (0x004f3b14, '00000000', '5f210deb', 'v38: cmp x10, x13, lsl #8'),
    (0x004f3b18, '00000000', 'dc50ff17', 'v38: b #0x4c7e88 (first child N_Temp: name and NUL only)'),
    (0x004f4b64, '00000000', '0ac089d2', 'v38: mov x10, #0x4e00'),
    (0x004f4b68, '00000000', 'eaabaaf2', 'v38: movk x10, #0x555f, lsl #16'),
    (0x004f4b6c, '00000000', 'ca2dcdf2', 'v38: movk x10, #0x696e, lsl #32'),
    (0x004f4b70, '00000000', '8a0ee0f2', 'v38: movk x10, #0x74, lsl #48'),
    (0x004f4b74, '00000000', '5f210ceb', 'v38: cmp x10, x12, lsl #8'),
    (0x004f4b78, '00000000', '81b0f054', 'v38: b.ne #0x4d6188'),
    (0x004f4b7c, '00000000', '2b72ff17', 'v38: b #0x4d1428 (parent N_Unit: name and NUL only)'),
    (0x015d4564, '00000000', '03040c5e', 'v38: mov s3, v0.s[1]'),
    (0x015d4568, '00000000', '07465d1c', 'v38: ldr s7, #0x168ee28'),
    (0x015d456c, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x015d4570, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x015d4574, '00000000', '6338301e', 'v38: fsub s3, s3, s16'),
    (0x015d4578, '00000000', '6318271e', 'v38: fdiv s3, s3, s7'),
    (0x015d457c, '00000000', 'e20a0014', 'v38: b #0x15d7104 (travel map road pass: spot on-screen test (-50..1130) in 16:9 pixels (next cave))'),
    (0x015d7104, '00000000', '6340101f', 'v38: fmadd s3, s3, s16, s16'),
    (0x015d7108, '00000000', 'd959fe17', 'v38: b #0x156d86c (travel map road pass: spot on-screen test (-50..1130) in 16:9 pixels)'),
    (0x0156d868, '03040c5e', '3f9b0114', 'v38: b #0x15d4564 (travel map road pass: spot on-screen test (-50..1130) in 16:9 pixels: b to the test-space y)'),
    (0x015ec844, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x015ec848, '00000000', '072f511c', 'v38: ldr s7, #0x168ee28'),
    (0x015ec84c, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x015ec850, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x015ec854, '00000000', '0038301e', 'v38: fsub s0, s0, s16'),
    (0x015ec858, '00000000', '0018271e', 'v38: fdiv s0, s0, s7'),
    (0x015ec85c, '00000000', '2caaff17', 'v38: b #0x15d710c (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels (next cave))'),
    (0x015d710c, '00000000', '0040101f', 'v38: fmadd s0, s0, s16, s16'),
    (0x015d7110, '00000000', 'a260fe17', 'v38: b #0x156f398 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels)'),
    (0x0156f394, '00040c5e', '2cf50114', 'v38: b #0x15ec844 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels: b to the test-space y)'),
    (0x015ef004, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x015ef008, '00000000', '07f14f1c', 'v38: ldr s7, #0x168ee28'),
    (0x015ef00c, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x015ef010, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x015ef014, '00000000', '0038301e', 'v38: fsub s0, s0, s16'),
    (0x015ef018, '00000000', '0018271e', 'v38: fdiv s0, s0, s7'),
    (0x015ef01c, '00000000', '3ea0ff17', 'v38: b #0x15d7114 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels (next cave))'),
    (0x015d7114, '00000000', '0040101f', 'v38: fmadd s0, s0, s16, s16'),
    (0x015d7118, '00000000', 'ae60fe17', 'v38: b #0x156f3d0 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels)'),
    (0x0156f3cc, '00040c5e', '0eff0114', 'v38: b #0x15ef004 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels: b to the test-space y)'),
    (0x015f3804, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x015f3808, '00000000', '07b14d1c', 'v38: ldr s7, #0x168ee28'),
    (0x015f380c, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x015f3810, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x015f3814, '00000000', '0038301e', 'v38: fsub s0, s0, s16'),
    (0x015f3818, '00000000', '0018271e', 'v38: fdiv s0, s0, s7'),
    (0x015f381c, '00000000', '92220014', 'v38: b #0x15fc264 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels (next cave))'),
    (0x015fc264, '00000000', '0040101f', 'v38: fmadd s0, s0, s16, s16'),
    (0x015fc268, '00000000', '68ccfd17', 'v38: b #0x156f408 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels)'),
    (0x0156f404, '00040c5e', '00110214', 'v38: b #0x15f3804 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels: b to the test-space y)'),
    (0x01601664, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x01601668, '00000000', '07be461c', 'v38: ldr s7, #0x168ee28'),
    (0x0160166c, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x01601670, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x01601674, '00000000', '0038301e', 'v38: fsub s0, s0, s16'),
    (0x01601678, '00000000', '0018271e', 'v38: fdiv s0, s0, s7'),
    (0x0160167c, '00000000', 'fceaff17', 'v38: b #0x15fc26c (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels (next cave))'),
    (0x015fc26c, '00000000', '0040101f', 'v38: fmadd s0, s0, s16, s16'),
    (0x015fc270, '00000000', '74ccfd17', 'v38: b #0x156f440 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels)'),
    (0x0156f43c, '00040c5e', '8a480214', 'v38: b #0x1601664 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels: b to the test-space y)'),
    (0x01611d44, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x01611d48, '00000000', '07873e1c', 'v38: ldr s7, #0x168ee28'),
    (0x01611d4c, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x01611d50, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x01611d54, '00000000', '0038301e', 'v38: fsub s0, s0, s16'),
    (0x01611d58, '00000000', '0018271e', 'v38: fdiv s0, s0, s7'),
    (0x01611d5c, '00000000', '46a9ff17', 'v38: b #0x15fc274 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels (next cave))'),
    (0x015fc274, '00000000', '0040101f', 'v38: fmadd s0, s0, s16, s16'),
    (0x015fc278, '00000000', '80ccfd17', 'v38: b #0x156f478 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels)'),
    (0x0156f474, '00040c5e', '348a0214', 'v38: b #0x1611d44 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels: b to the test-space y)'),
    (0x0161a964, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x0161a968, '00000000', '07263a1c', 'v38: ldr s7, #0x168ee28'),
    (0x0161a96c, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x0161a970, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x0161a974, '00000000', '0038301e', 'v38: fsub s0, s0, s16'),
    (0x0161a978, '00000000', '0018271e', 'v38: fdiv s0, s0, s7'),
    (0x0161a97c, '00000000', '3a100014', 'v38: b #0x161ea64 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels (next cave))'),
    (0x0161ea64, '00000000', '0040101f', 'v38: fmadd s0, s0, s16, s16'),
    (0x0161ea68, '00000000', '9242fd17', 'v38: b #0x156f4b0 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels)'),
    (0x0156f4ac, '00040c5e', '2ead0214', 'v38: b #0x161a964 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels: b to the test-space y)'),
    (0x016226e4, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x016226e8, '00000000', '073a361c', 'v38: ldr s7, #0x168ee28'),
    (0x016226ec, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x016226f0, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x016226f4, '00000000', '0038301e', 'v38: fsub s0, s0, s16'),
    (0x016226f8, '00000000', '0018271e', 'v38: fdiv s0, s0, s7'),
    (0x016226fc, '00000000', 'dcf0ff17', 'v38: b #0x161ea6c (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels (next cave))'),
    (0x0161ea6c, '00000000', '0040101f', 'v38: fmadd s0, s0, s16, s16'),
    (0x0161ea70, '00000000', '9e42fd17', 'v38: b #0x156f4e8 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels)'),
    (0x0156f4e4, '00040c5e', '80cc0214', 'v38: b #0x16226e4 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels: b to the test-space y)'),
    (0x01623f04, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x01623f08, '00000000', '0779351c', 'v38: ldr s7, #0x168ee28'),
    (0x01623f0c, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x01623f10, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x01623f14, '00000000', '0038301e', 'v38: fsub s0, s0, s16'),
    (0x01623f18, '00000000', '0018271e', 'v38: fdiv s0, s0, s7'),
    (0x01623f1c, '00000000', 'd6eaff17', 'v38: b #0x161ea74 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels (next cave))'),
    (0x0161ea74, '00000000', '0040101f', 'v38: fmadd s0, s0, s16, s16'),
    (0x0161ea78, '00000000', 'aa42fd17', 'v38: b #0x156f520 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels)'),
    (0x0156f51c, '00040c5e', '7ad20214', 'v38: b #0x1623f04 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels: b to the test-space y)'),
    (0x0162a8c4, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x0162a8c8, '00000000', '072b321c', 'v38: ldr s7, #0x168ee28'),
    (0x0162a8cc, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x0162a8d0, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x0162a8d4, '00000000', '0038301e', 'v38: fsub s0, s0, s16'),
    (0x0162a8d8, '00000000', '0018271e', 'v38: fdiv s0, s0, s7'),
    (0x0162a8dc, '00000000', '6a3e0014', 'v38: b #0x163a284 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels (next cave))'),
    (0x0163a284, '00000000', '0040101f', 'v38: fmadd s0, s0, s16, s16'),
    (0x0163a288, '00000000', '54d7fc17', 'v38: b #0x156ffd8 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels)'),
    (0x0156ffd4, '00040c5e', '3cea0214', 'v38: b #0x162a8c4 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels: b to the test-space y)'),
    (0x0164da24, '00000000', '00040c5e', 'v38: mov s0, v0.s[1]'),
    (0x0164da28, '00000000', '07a0201c', 'v38: ldr s7, #0x168ee28'),
    (0x0164da2c, '00000000', 'e880a852', 'v38: mov w8, #0x44070000'),
    (0x0164da30, '00000000', '1001271e', 'v38: fmov s16, w8'),
    (0x0164da34, '00000000', '0038301e', 'v38: fsub s0, s0, s16'),
    (0x0164da38, '00000000', '0018271e', 'v38: fdiv s0, s0, s7'),
    (0x0164da3c, '00000000', '14b2ff17', 'v38: b #0x163a28c (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels (next cave))'),
    (0x0163a28c, '00000000', '0040101f', 'v38: fmadd s0, s0, s16, s16'),
    (0x0163a290, '00000000', '09dafc17', 'v38: b #0x1570ab4 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels)'),
    (0x01570ab0, '00040c5e', 'dd730314', 'v38: b #0x164da24 (travel map road pass: road sample on-screen test (0..1080) in 16:9 pixels: b to the test-space y)'),
    (0x005d6944, '00000000', '0a8089d2', 'v38: mov x10, #0x4c00'),
    (0x005d6948, '00000000', 'ea2ba9f2', 'v38: movk x10, #0x495f, lsl #16'),
    (0x005d694c, '00000000', 'cacdccf2', 'v38: movk x10, #0x666e, lsl #32'),
    (0x005d6950, '00000000', 'ea0de0f2', 'v38: movk x10, #0x6f, lsl #48'),
    (0x005d6954, '00000000', '5f210beb', 'v38: cmp x10, x11, lsl #8'),
    (0x005d6958, '00000000', '6081fe54', 'v38: b.eq #0x5d3984'),
    (0x005d695c, '00000000', 'd27dfe17', 'v38: b #0x5760a4 (v23: pane exactly L_Info, name and NUL only)'),
    (0x005d8084, '00000000', '0a8089d2', 'v38: mov x10, #0x4c00'),
    (0x005d8088, '00000000', 'ea2ba9f2', 'v38: movk x10, #0x495f, lsl #16'),
    (0x005d808c, '00000000', 'cacdccf2', 'v38: movk x10, #0x666e, lsl #32'),
    (0x005d8090, '00000000', 'ea0de0f2', 'v38: movk x10, #0x6f, lsl #48'),
    (0x005d8094, '00000000', '5f210ceb', 'v38: cmp x10, x12, lsl #8'),
    (0x005d8098, '00000000', 'e01edb54', 'v38: b.eq #0x58e474'),
    (0x005d809c, '00000000', '1351fb17', 'v38: b #0x4ac4e8 (v27: parent exactly L_Info, name and NUL only)'),
    (0x01680f54, '00000000', 'a3f6061c', 'v38: ldr s3, #0x168ee28'),
    (0x01680f58, '00000000', '2118231e', 'v38: fdiv s1, s1, s3'),
    (0x01680f5c, '00000000', '5c470014', 'v38: b #0x1692ccc (travel map plate edge fade: |540 - y| / top (16:9 fade at the same camera))'),
    (0x01692cc8, '21182c1e', 'a3b8ff17', 'v38: b #0x1680f54 (travel map plate edge fade: y against the 4:3 picture, not the 16:9 band)'),
]

# Screen shape (Game settings › Aspect ratio › Screen shape): every value above that depends on the 4:3 shape is read from one of seven words instead of being part of an
# instruction, so the host can lay the UI out for any shape from 1:1 to 16:9 by writing those words at load (game.tsv shape_table, loader.c shape_apply). The words hold the
# 4:3 values, so the variant is the 4:3 mod as before when nothing writes them (4:3 itself, or a host without shape_apply). The 21:9 variant below reads the same words with
# their 21:9 values (game.tsv's second shape_table row: 16:9 to 4:1). Each site's fmov / mov becomes an `ldr` of its
# word (one instruction, any value); the words are zero padding after a ret, out of the rule chains. Checked on a PC emulator at 1:1, 5:4 (generated only), 4:3, 7:5, 3:2
# and 16:10: title, world map, World Map menu, tutorials, a map battle's forecast and combat (1:1) lay out against the picture's edges as the 4:3 mod does.
#   cam      0xb52094  the 3D camera's height / width (0xb51e38; 4:3 0.75)
#   squeeze  0x55f5b8  the UI projection's y row and the scissor's y (0x55f618, 0x574568, 0x59c550; 4:3 0.75 = shape x 9/16)
#   shift    0x560328  the edge rule's move and L_Info's (0x58e5c4, 0x5d7988; 4:3 180 = (1920 / shape - 1080) / 2)
#   nshift   0x560398  the obelisk Fade's move (0x5cd904; 4:3 -180)
#   fade     0x560598  the obelisk Fade's y scale (0x5cd910; 4:3 1.5 = 1 + shift / 360)
#   top      0x168ee28 the travel map backdrop's top edge (0x168ed78; 4:3 720 = 960 / shape)
#   stretch  0x5605a8  the overlay rule's y scale (0x5a3c88, with 0x57f04c a nop; 4:3 4/3 = 1920 / shape / 1080)
_SHAPE_WORDS = {'cam': 0xb52094, 'squeeze': 0x55f5b8, 'shift': 0x560328, 'nshift': 0x560398, 'fade': 0x560598, 'top': 0x168ee28, 'stretch': 0x5605a8}


def _ldr(rt, pc, lit, base):   # ldr s<rt> (base 0x1c000000) / w<rt> (0x18000000), <literal at lit>
    return (base | ((((lit - pc) // 4) & 0x7ffff) << 5) | rt).to_bytes(4, 'little').hex()


def _shape(cuts):
    import struct
    t, s, w = _SHAPE_WORDS, 0x1c000000, 0x18000000
    new = {0xb51e38: _ldr(1, 0xb51e38, t['cam'], s), 0x55f618: _ldr(27, 0x55f618, t['squeeze'], s), 0x574568: _ldr(1, 0x574568, t['squeeze'], s),
           0x59c550: _ldr(21, 0x59c550, t['squeeze'], s), 0x58e5c4: _ldr(10, 0x58e5c4, t['shift'], w), 0x5d7988: _ldr(10, 0x5d7988, t['shift'], w),
           0x5cd904: _ldr(10, 0x5cd904, t['nshift'], w), 0x5cd910: _ldr(19, 0x5cd910, t['fade'], s), 0x168ed78: _ldr(8, 0x168ed78, t['top'], w),
           0x5a3c88: _ldr(10, 0x5a3c88, t['stretch'], w), 0x57f04c: '1f2003d5'}
    out = [(o, orig, new[o], why + ' (Screen shape: its value from _SHAPE_WORDS)') if o in new else (o, orig, nw, why) for o, orig, nw, why in cuts]
    assert len({c[0] for c in out} & set(new)) == len(new)
    vals = {'cam': 0.75, 'squeeze': 0.75, 'shift': 180.0, 'nshift': -180.0, 'fade': 1.5, 'top': 720.0, 'stretch': 4 / 3}
    return out + [(t[k], '00000000', struct.pack('<f', vals[k]).hex(), f'Screen shape table: {k} (4:3 {vals[k]:g})') for k in t]


# v36: storing an item when the inventory is full (Common_SendUnitItem: "Select an item to put in storage", after a chest or a drop in battle).
# Its unit header L_UnitInfo (y 396) sits right above the item list L_EquipList (y 214), both under the root. The list took the edge move,
# 180 up to the 4:3 top edge, but v11 exempts every pane named L_UnitIn* from the rules (for the unit details screens), so the header stayed
# and the list's top rows slid under it. A pane named L_UnitIn* at layout y 396 (only this one, in all the game's layouts) now takes the rules
# as any pane does, so header and list move up together; every other L_UnitIn* keeps v11's exemption (cave 0x58f448, from 0x58c948).
_UI_V36 = [
    (0x0058f448, '00000000', '0a6c4079', 'v36: ldrh w10, [x0, #0x36] (top half of its layout y)'),
    (0x0058f44c, '00000000', '4a114051', 'v36: sub w10, w10, #0x4000'),
    (0x0058f450, '00000000', '5f190f71', 'v36: cmp w10, #0x3c6 (y 396 to 397.99: Common_SendUnitItem L_UnitInfo)'),
    (0x0058f454, '00000000', '8ae98bd2', 'v36: mov x10, #0x5f4c ("L_", as the name chain had it)'),
    (0x0058f458, '00000000', 'a0a7fe54', 'v36: b.eq 0x58c94c (the item storage header: on through the rules)'),
    (0x0058f45c, '00000000', '06fcff17', 'v36: b 0x58e474 (other L_UnitIn*: no rules, as v11)'),
]


# v39: the World Map's roads and road spots (Gmap SpotList / ProcGmapMap) are not ui2d panes: the game writes them as sprites in 1920 x 1080
# pixels (map spot x zoom + 960, 540 - ...) into the engine's 2D sprite pass, which maps those pixels onto the whole render target through its
# viewport (0x19ce430: x 0, y 0, the target's width and height). The UI projection is squeezed, that pass was not, so at 4:3 the roads sat 4/3
# as far from the centre on y as the map under them (and at 21:9 1.31 as far on x). The viewport is now squeezed the same way: its height times
# the squeeze word, centred (cave 0x104404 / 0x104644; the wide variant squeezes its width, see _WIDE_SWAPS). Found on a PC emulator by
# squeezing each viewport of the pass in turn. Only batches in sprite mode 3 (+0x6c of the batch state, renderer +0x43fc) with +0x20 0 (renderer +0x43b0), as ProcGmapMap sets them for the roads,
# are squeezed: the pass also draws the full-screen black of the load fade, which squeezed left the map showing above and below (or at the
# sides) for a frame after every load (seen in 5 fps bursts of a map load next to 16:9).
_UI_V39 = [
    (0x019ce450, '03114029', 'edd79c17', 'v39: b 0x104404 (the sprite pass viewport, squeezed)'),
    (0x00104404, '00000000', '03114029', 'v39: ldp w3, w4, [x8] (the render target width, height (as the game))'),
    (0x00104408, '00000000', '106f40b9', "v39: ldr w16, [x24, #0x6c] (the batch's sprite mode (+0x6c, renderer +0x43fc))"),
    (0x0010440c, '00000000', '1f0e0071', 'v39: cmp w16, #3 (3: drawn in 1920 x 1080 pixels)'),
    (0x00104410, '00000000', '21160054', 'v39: b.ne 0x1046d4 (other batches: on to the way back, full viewport as the game)'),
    (0x00104414, '00000000', '102340b9', "v39: ldr w16, [x24, #0x20] (the batch's +0x20 (renderer +0x43b0: 0 for ProcGmapMap's roads, set by the fades))"),
    (0x00104418, '00000000', '1f020071', 'v39: cmp w16, #0'),
    (0x0010441c, '00000000', '8a000014', 'v39: b 0x104644'),
    (0x00104644, '00000000', '81040054', 'v39: b.ne 0x1046d4 (other batches: on to the way back, full viewport as the game)'),
    (0x00104648, '00000000', '9000221e', 'v39: scvtf s16, w4 (its height)'),
    (0x0010464c, '00000000', 'd02200f0', "v39: adrp x16, the squeeze word's page"),
    (0x00104650, '00000000', '11ba45bd', 'v39: ldr s17, [x16, #0x5b8] (the squeeze word)'),
    (0x00104654, '00000000', '110a311e', 'v39: fmul s17, s16, s17 (height x squeeze)'),
    (0x00104658, '00000000', '103a311e', 'v39: fsub s16, s16, s17'),
    (0x0010465c, '00000000', '1a000014', 'v39: b 0x1046c4'),
    (0x001046c4, '00000000', '12102c1e', 'v39: fmov s18, #0.5'),
    (0x001046c8, '00000000', '100a321e', 'v39: fmul s16, s16, s18 (y: the rest split above and below)'),
    (0x001046cc, '00000000', '0202381e', 'v39: fcvtzs w2, s16 (viewport y)'),
    (0x001046d0, '00000000', '2402381e', 'v39: fcvtzs w4, s17 (viewport height)'),
    (0x001046d4, '00000000', '60276314', 'v39: b 0x19ce454'),
]


# VARIANT_CUTS['219']: the same mod for a picture WIDER than 16:9 (21:9, and through Screen shape any shape from 16:9 to 4:1). The 3D camera gets the
# wider shape (more at the sides). The 2D layer is laid out the way the 4:3 variant lays it out, turned on its side: 1080 x shape wide, squeezed into
# the 16:9 frame on x (the squeeze 4:3 puts on the projection's y row goes on its x row), and what sits in a side band at 16:9 moves to that side's
# edge, so the HUD's corners stay in the picture's corners and what is in the middle stays in the middle. The y edge rule is off (no room is added
# above or below). The scissor and the two full-screen stretches (the overlay rule, the obelisk Fade) work on x.
# Instructions that change against the 4:3 variant (each a word of it):
#   0x55f614 ldr q26, [x2]          / 0x55d98c str q26, [x2]          the UI matrix's x row is the one scaled (4:3: the y row at +0x10)
#   0x574564 ldr q0, [x0, #0x10]    / 0x574570 str q0, [x0, #0x10]    the second form of it (4:3: +0x20)
#   0x59c554 fmul s17, s17, s21     / 0x59c558 fmul s7, s7, s21        the scissor's x scale and x offset (4:3: s16 / s6, its y)
#   0x57f054 fmul s4, s4, s19       / 0x5cd914 fmul s4, s4, s19        the overlay rule's and the Fade's x scale (4:3: s1, their y scale)
#   0x58e5c4 mov w10, #0            / 0x5d7988 mov w10, #0             no y edge move, no L_Info move up (4:3: the shift word)
#   0x58f004 b SIDE      a pane under the screen's centre that reaches the rules (4:3: fadd s16, s16, s2, which SIDE ends with)
#   0x586354 b.ne PY     its parent is off the centre's y (4:3: b.ne 0x5c03c4)
#   0x570988 b.ne PX     its parent is on the centre's y but off its x (4:3: b.ne 0x56ce04)
#   0x5caa70 / 0x5caa78 b.ne ROOTLEAF   a full-width pane under the centre, under 960 tall, not the Fade (4:3: b.ne 0x58faac)
#   0x19ce450 b VP     the engine's 2D sprite pass viewport (the World Map's roads): squeezed on x (4:3: v39's cave, on y)
#   0xa7f144 / 0x80edb4 / 0x156bf24 / 0xb81c00   v37's and v25's 4:3 y scaling off (their original words): at a wide shape the world-to-screen
#             helper keeps its 16:9 pixels, so every on-screen test of the game's (x 0..1920, y 0..1080) stays right as it is; the UI placed from
#             those pixels is widened where its layout x is made instead (WX, WB, WH1..3 below). v38's tests in y take the top word, 540 here: as is.
#   v38's container exits for UI the game places from the helper (parent N_Spot 0x4ac4f8 / 0x4e3eb8, N_AccessPoint 0x4b13b8, N_Unit 0x4d5928,
#             N_Command 0x4ddfe8): b.eq WX (the World Map overlay's exits, N_Pin and the rest, place by map spot and stay as v38 has them)
#   0x162fb18 / 0x1633fb0 / 0x9b19e4 / 0x9b2fac   b WB / WH1 / WH2 / WH3: the battle map's unit info and hold icon and two more world points,
#             where the game makes a layout x (x - 960) from the helper's pixel (these words are added to the 4:3 list, not swapped)
# The rules (_WIDE_CAVES and _WIDE_ENTRY, zero padding after a ret): generated from the symbolic listing wide.prog by genwide.py, both in this folder;
# `genwide.py <main> --check` regenerates them from the game's main and compares every word and entry point with this file, --write puts them here:
#   SIDE      a pane 240 or more from the centre at 16:9 moves by the shape word shift ((1080 x shape - 1920) / 2: 300 at 21:9) to its side.
#             Before that: the unit details' left column (Battle_UnitInfoDetail Left: a 30 x 30 group whose first child is a part laid out
#             3400 x 1625) moves left by the shift as one block; the World Map's pin layer (a pane holding N_Pin, i.e. Gmap_UI_MapInfo_Pin's
#             N_Body, which the game places on the map, or a part under one of its groups) keeps the place the game gives it (as v38 does at 4:3).
#             The map picture (a part laid out 1474 x 1066: the World Map's L_Img at x 220, inside the centre band) right of the centre
#             moves right by the shift, so it ends at the picture's right edge as at 16:9 instead of 300 short of it with a hard cloud edge;
#             the game places the pin layer and the roads from it, so they follow. Its own left edge (dark smoke, hidden by the menu at 16:9)
#             now shows as a faint step between the menu and the map.
#   ROOTLEAF  a full-width pane with no panes in it (a backdrop) is stretched on x from the centre: x and its x scale times the shape word stretch
#             (shape x 9/16), so it spans the picture; no further rule.
#   PY        under an empty 0x0 group centred on x (Common_Header N_Bg), a full-width leaf is stretched as ROOTLEAF does (the header's Bg, 1920x80
#             at x -960). Then, as PX:
#   PX / OTHER a pane whose parent is right under the root keeps its parent's move, unless parent and pane lie in opposite side bands: it then
#             moves by the difference between its own side's move and its parent's, both read from the 16:9 layout (the parent's x and its own).
#             The panes of a parent in the middle stay with it (the Adventure Guide's quest columns). The Common_Header
#             N_Root (30x40 at x -910, moved left) holds the title (A_Title, x 0: stays with it) and the Gold / Renown block (A_Stock, x 1829: at
#             919 on the screen, so it moves right by twice the shift). Other parents' panes are as at 4:3.
#   VP        the sprite pass viewport (from 0x19ce450): x = width x (1 - squeeze) / 2, width x squeeze, so the World Map's roads and road
#             spots (1920 x 1080 sprites) are squeezed with the layout and lie on the map.
#   WX        UI on a world point (travel map spot names, Dagsion name tags, army markers and command menu): its layout x times the shape word
#             stretch (shape x 9/16: the wide layout is that much wider than the 16:9 pixels the game placed it by), then no further rule.
#   WB, WH1..3 the same stretch where the game turns the helper's pixel into a layout x: the battle map's unit info on each unit
#             (Battle_UnitInfoOnMap N_Root, 0x162fb18), the hold icon (N_IconHold, 0x1633fb0) and the points at 0x9b19e4 / 0x9b2fac.
#   ROOTCHK   a pane named N_Map right under a layout root that has no parent (the battle minimap, Common_MiniMap, whose root the game places at
#             the top right) moves to its side by its place on the screen (the root's x + its own). Other such roots (world-placed popups) stay.
_WIDE_SWAPS = {0x55f614: '5a00c03d', 0x55d98c: '5a00803d', 0x574564: '0004c03d', 0x574570: '0004803d',
               0x59c554: '310a351e', 0x59c558: 'e708351e', 0x57f054: '8408331e', 0x5cd914: '8408331e',
               0x58e5c4: '0a008052', 0x5d7988: '0a008052'}
_WIDE_ENTRY = {'SIDE': 0x50216c, 'PY': 0x5154c8, 'PX': 0x51afa4, 'ROOTLEAF': 0x514d8c, 'VP': 0x523408, 'WX': 0x52746c, 'WB': 0x527584, 'WH1': 0x527c64, 'WH2': 0x529e8c, 'WH3': 0x52c008, 'WC': 0x52ee44, 'WZ': 0x52f384}
_WIDE_DEFAULT = 21 / 9
_WIDE_CAVES = [
    (0x5010e8, '00008042', '.float 64 (F64)'),
    (0x5010ec, '00007043', '.float 240 (BAND)'),
    (0x5010f0, '0000ed44', '.float 1896 (FULL)'),
    (0x50216c, '0c2840f9', 'ldr x12, [x0, #0x50]'),
    (0x502170, '0a3ea8d2', 'mov x10, #0x41f00000'),
    (0x502174, '0a3ee8f2', 'movk x10, #0x41f0, lsl #48'),
    (0x502178, '9f010aeb', 'cmp x12, x10'),
    (0x50217c, 'e40c0014', 'b 0x50550c'),
    (0x50550c, '018d0454', 'b.ne S_band'),
    (0x505510, '0a1440f9', 'ldr x10, [x0, #0x28]'),
    (0x505514, '0b800091', 'add x11, x0, #0x20'),
    (0x505518, '5f010beb', 'cmp x10, x11'),
    (0x50551c, 'db160014', 'b 0x50b088'),
    (0x50b088, '20b10154', 'b.eq S_band'),
    (0x50b08c, '4c2540f9', 'ldr x12, [x10, #0x48]'),
    (0x50b090, '0b0090d2', 'mov x11, #0x8000'),
    (0x50b094, '8baaa8f2', 'movk x11, #0x4554, lsl #16'),
    (0x50b098, '0b00c4f2', 'movk x11, #0x2000, lsl #32'),
    (0x50b09c, '3c070014', 'b 0x50cd8c'),
    (0x50cd8c, '6b99e8f2', 'movk x11, #0x44cb, lsl #48'),
    (0x50cd90, '9f010beb', 'cmp x12, x11'),
    (0x50cd94, 'c1c80054', 'b.ne S_band'),
    (0x50cd98, '91ac291c', 'ldr s17, =SHIFT'),
    (0x50cd9c, '3b000014', 'b 0x50ce88'),
    (0x50ce88, '0038311e', 'fsub s0, s0, s17'),
    (0x50ce8c, 'f41d0014', 'b S_done'),
    (0x50e6ac, '0c2840f9', 'ldr x12, [x0, #0x50]'),
    (0x50e6b0, '0a0088d2', 'mov x10, #0x4000'),
    (0x50e6b4, '0a97a8f2', 'movk x10, #0x44b8, lsl #16'),
    (0x50e6b8, '0a00c8f2', 'movk x10, #0x4000, lsl #32'),
    (0x50e6bc, 'db040014', 'b 0x50fa28'),
    (0x50fa28, 'aa90e8f2', 'movk x10, #0x4485, lsl #48'),
    (0x50fa2c, '9f010aeb', 'cmp x12, x10'),
    (0x50fa30, 'a1850054', 'b.ne S_pins'),
    (0x50fa34, '0820201e', 'fcmp s0, #0.0'),
    (0x50fa38, '6d850054', 'b.le S_pins'),
    (0x50fa3c, '1b030014', 'b 0x5106a8'),
    (0x5106a8, '11e4271c', 'ldr s17, =SHIFT'),
    (0x5106ac, '0028311e', 'fadd s0, s0, s17'),
    (0x5106b0, 'eb0f0014', 'b S_done'),
    (0x510ae4, 'eb37bea9', 'stp x11, x13, [sp, #-0x20]!'),
    (0x510ae8, 'ee3f01a9', 'stp x14, x15, [sp, #0x10]'),
    (0x510aec, 'cce98bd2', 'mov x12, #0x5f4e'),
    (0x510af0, '0c2aadf2', 'movk x12, #0x6950, lsl #16'),
    (0x510af4, 'cc0dc0f2', 'movk x12, #0x6e, lsl #32'),
    (0x510af8, 'ee0300aa', 'mov x14, x0'),
    (0x510afc, '4b000014', 'b 0x510c28'),
    (0x510c28, '4f0080d2', 'mov x15, #2'),
    (0x510c2c, 'cd810091', 'add x13, x14, #0x20'),
    (0x510c30, 'ca1140f9', 'ldr x10, [x14, #0x20]'),
    (0x510c34, '5f010deb', 'cmp x10, x13'),
    (0x510c38, 'a0220054', 'b.eq S_next'),
    (0x510c3c, '44000014', 'b 0x510d4c'),
    (0x510d4c, '4b5540f9', 'ldr x11, [x10, #0xa8]'),
    (0x510d50, '6bbd4092', 'and x11, x11, #0xffffffffffff'),
    (0x510d54, '7f010ceb', 'cmp x11, x12'),
    (0x510d58, '60900154', 'b.eq S_pin'),
    (0x510d5c, '22000014', 'b 0x510de4'),
    (0x510de4, '4a0140f9', 'ldr x10, [x10]'),
    (0x510de8, '93ffff17', 'b S_kid'),
    (0x51108c, 'ef0500f1', 'subs x15, x15, #1'),
    (0x511090, 'c0a40154', 'b.eq S_nopin'),
    (0x511094, '0e0c40f9', 'ldr x14, [x0, #0x18]'),
    (0x511098, '8ea401b4', 'cbz x14, S_nopin'),
    (0x51109c, 'c4090014', 'b 0x5137ac'),
    (0x5137ac, 'ce0d40f9', 'ldr x14, [x14, #0x18]'),
    (0x5137b0, 'ce6b00b4', 'cbz x14, S_nopin'),
    (0x5137b4, '1ef5ff17', 'b S_try'),
    (0x513f64, 'ee3f41a9', 'ldp x14, x15, [sp, #0x10]'),
    (0x513f68, 'eb37c2a8', 'ldp x11, x13, [sp], #0x20'),
    (0x513f6c, 'bc010014', 'b S_done'),
    (0x514528, 'ee3f41a9', 'ldp x14, x15, [sp, #0x10]'),
    (0x51452c, 'eb37c2a8', 'ldp x11, x13, [sp], #0x20'),
    (0x514530, '11c0201e', 'fabs s17, s0'),
    (0x514534, 'd25df61c', 'ldr s18, =BAND'),
    (0x514538, '2022321e', 'fcmp s17, s18'),
    (0x51453c, '42000014', 'b 0x514644'),
    (0x514644, 'cb000054', 'b.lt S_done'),
    (0x514648, '11e7251c', 'ldr s17, =SHIFT'),
    (0x51464c, '3342211e', 'fneg s19, s17'),
    (0x514650, '0820201e', 'fcmp s0, #0.0'),
    (0x514654, '31ce331e', 'fcsel s17, s17, s19, gt'),
    (0x514658, '0028311e', 'fadd s0, s0, s17'),
    (0x51465c, '83010014', 'b 0x514c68'),
    (0x514c68, '102a221e', 'fadd s16, s16, s2'),
    (0x514c6c, 'e7e80114', 'b 0x58f008'),
    (0x514d8c, '0a1440f9', 'ldr x10, [x0, #0x28]'),
    (0x514d90, '0b800091', 'add x11, x0, #0x20'),
    (0x514d94, '5f010beb', 'cmp x10, x11'),
    (0x514d98, 'a1683d54', 'b.ne 0x58faac'),
    (0x514d9c, '42000014', 'b 0x514ea4'),
    (0x514ea4, '32b8251c', 'ldr s18, =STRETCH'),
    (0x514ea8, '8408321e', 'fmul s4, s4, s18'),
    (0x514eac, '0008321e', 'fmul s0, s0, s18'),
    (0x514eb0, '71e50114', 'b 0x58e474'),
    (0x5154c8, '322940fd', 'ldr d18, [x9, #0x50]'),
    (0x5154cc, '4a02669e', 'fmov x10, d18'),
    (0x5154d0, 'ead601b5', 'cbnz x10, PY_top'),
    (0x5154d4, '2822201e', 'fcmp s17, #0.0'),
    (0x5154d8, 'a1d60154', 'b.ne PY_top'),
    (0x5154dc, '44000014', 'b 0x5155ec'),
    (0x5155ec, '125040bd', 'ldr s18, [x0, #0x50]'),
    (0x5155f0, '13d8f51c', 'ldr s19, =FULL'),
    (0x5155f4, '4022331e', 'fcmp s18, s19'),
    (0x5155f8, 'abcd0154', 'b.lt PY_top'),
    (0x5155fc, 'b4050014', 'b 0x516ccc'),
    (0x516ccc, '0a1440f9', 'ldr x10, [x0, #0x28]'),
    (0x516cd0, '0b800091', 'add x11, x0, #0x20'),
    (0x516cd4, '5f010beb', 'cmp x10, x11'),
    (0x516cd8, 'a1160154', 'b.ne PY_top'),
    (0x516cdc, '3c070014', 'b 0x5189cc'),
    (0x5189cc, 'f2de231c', 'ldr s18, =STRETCH'),
    (0x5189d0, '8408321e', 'fmul s4, s4, s18'),
    (0x5189d4, '0008321e', 'fmul s0, s0, s18'),
    (0x5189d8, 'a7d60114', 'b 0x58e474'),
    (0x518fac, '2a0d40f9', 'ldr x10, [x9, #0x18]'),
    (0x518fb0, 'aa5e04b4', 'cbz x10, ROOTCHK'),
    (0x518fb4, '4b0d40f9', 'ldr x11, [x10, #0x18]'),
    (0x518fb8, '6ba053b5', 'cbnz x11, 0x5c03c4'),
    (0x518fbc, 'ec0c0014', 'b OTHER'),
    (0x51afa4, '2a0d40f9', 'ldr x10, [x9, #0x18]'),
    (0x51afa8, 'eaf228b4', 'cbz x10, 0x56ce04'),
    (0x51afac, '4b0d40f9', 'ldr x11, [x10, #0x18]'),
    (0x51afb0, 'abf228b5', 'cbnz x11, 0x56ce04'),
    (0x51afb4, 'ee040014', 'b OTHER'),
    (0x51c36c, '303140bd', 'ldr s16, [x9, #0x30]'),
    (0x51c370, '11c2201e', 'fabs s17, s16'),
    (0x51c374, 'd26bf21c', 'ldr s18, =BAND'),
    (0x51c378, '2022321e', 'fcmp s17, s18'),
    (0x51c37c, '44050014', 'b 0x51d88c'),
    (0x51d88c, 'f103271e', 'fmov s17, wzr'),
    (0x51d890, 'eb250054', 'b.lt O_p'),
    (0x51d894, 'b154211c', 'ldr s17, =SHIFT'),
    (0x51d898, '3342211e', 'fneg s19, s17'),
    (0x51d89c, '2a010014', 'b 0x51dd44'),
    (0x51dd44, '0822201e', 'fcmp s16, #0.0'),
    (0x51dd48, '31ce331e', 'fcsel s17, s17, s19, gt'),
    (0x51dd4c, '102a201e', 'fadd s16, s16, s0'),
    (0x51dd50, '13c2201e', 'fabs s19, s16'),
    (0x51dd54, '6022321e', 'fcmp s19, s18'),
    (0x51dd58, 'f303271e', 'fmov s19, wzr'),
    (0x51dd5c, '54040014', 'b 0x51eeac'),
    (0x51eeac, '2bcd0054', 'b.lt O_c'),
    (0x51eeb0, 'd3a3201c', 'ldr s19, =SHIFT'),
    (0x51eeb4, '0822201e', 'fcmp s16, #0.0'),
    (0x51eeb8, 'cccc0054', 'b.gt O_c'),
    (0x51eebc, '64060014', 'b 0x52084c'),
    (0x52084c, '7342211e', 'fneg s19, s19'),
    (0x520850, '320a331e', 'fmul s18, s17, s19'),
    (0x520854, '4822201e', 'fcmp s18, #0.0'),
    (0x520858, 'eae03654', 'b.ge 0x58e474'),
    (0x52085c, '83040014', 'b 0x521a68'),
    (0x521a68, '733a311e', 'fsub s19, s19, s17'),
    (0x521a6c, '0028331e', 'fadd s0, s0, s19'),
    (0x521a70, '81b20114', 'b 0x58e474'),
    (0x521b84, '6cbd4092', 'and x12, x11, #0xffffffffffff'),
    (0x521b88, 'cae98bd2', 'mov x10, #0x5f4e'),
    (0x521b8c, 'aa29acf2', 'movk x10, #0x614d, lsl #16'),
    (0x521b90, '0a0ec0f2', 'movk x10, #0x70, lsl #32'),
    (0x521b94, '9f010aeb', 'cmp x12, x10'),
    (0x521b98, '61414f54', 'b.ne 0x5c03c4'),
    (0x521b9c, '4a030014', 'b 0x5228c4'),
    (0x5228c4, '322a201e', 'fadd s18, s17, s0'),
    (0x5228c8, '53c2201e', 'fabs s19, s18'),
    (0x5228cc, '1041ef1c', 'ldr s16, =BAND'),
    (0x5228d0, '6022301e', 'fcmp s19, s16'),
    (0x5228d4, '0bdd3554', 'b.lt 0x58e474'),
    (0x5228d8, '90d21e1c', 'ldr s16, =SHIFT'),
    (0x5228dc, '5b000014', 'b 0x522a48'),
    (0x522a48, '1342211e', 'fneg s19, s16'),
    (0x522a4c, '4822201e', 'fcmp s18, #0.0'),
    (0x522a50, '10ce331e', 'fcsel s16, s16, s19, gt'),
    (0x522a54, '0028301e', 'fadd s0, s0, s16'),
    (0x522a58, '87ae0114', 'b 0x58e474'),
    (0x523408, '03114029', 'ldp w3, w4, [x8]'),
    (0x52340c, '106f40b9', 'ldr w16, [x24, #0x6c]'),
    (0x523410, '1f0e0071', 'cmp w16, #3'),
    (0x523414, '41c90154', 'b.ne VP_out'),
    (0x523418, '102340b9', 'ldr w16, [x24, #0x20]'),
    (0x52341c, '0c0c0014', 'b 0x52644c'),
    (0x52644c, '1f020071', 'cmp w16, #0'),
    (0x526450, '61470054', 'b.ne VP_out'),
    (0x526454, '7000221e', 'scvtf s16, w3'),
    (0x526458, '118b1c1c', 'ldr s17, =SQUEEZE'),
    (0x52645c, '32020014', 'b 0x526d24'),
    (0x526d24, '110a311e', 'fmul s17, s16, s17'),
    (0x526d28, '103a311e', 'fsub s16, s16, s17'),
    (0x526d2c, '12102c1e', 'fmov s18, #0.5'),
    (0x526d30, '100a321e', 'fmul s16, s16, s18'),
    (0x526d34, '0102381e', 'fcvtzs w1, s16'),
    (0x526d38, '2302381e', 'fcvtzs w3, s17'),
    (0x526d3c, 'c69d5214', 'b 0x19ce454'),
    (0x52746c, 'f1891c1c', 'ldr s17, =STRETCH'),
    (0x527470, '0008311e', 'fmul s0, s0, s17'),
    (0x527474, '009c0114', 'b 0x58e474'),
    (0x527584, '6028201e', 'fadd s0, s3, s0'),
    (0x527588, '10811c1c', 'ldr s16, =STRETCH'),
    (0x52758c, '0008301e', 'fmul s0, s0, s16'),
    (0x527590, '63214414', 'b 0x162fb1c'),
    (0x527c64, '0128211e', 'fadd s1, s0, s1'),
    (0x527c68, '104a1c1c', 'ldr s16, =STRETCH'),
    (0x527c6c, '2108301e', 'fmul s1, s1, s16'),
    (0x527c70, 'd1304414', 'b 0x1633fb4'),
    (0x529e8c, '0128211e', 'fadd s1, s0, s1'),
    (0x529e90, 'd0381b1c', 'ldr s16, =STRETCH'),
    (0x529e94, '2108301e', 'fmul s1, s1, s16'),
    (0x529e98, 'd41e1214', 'b 0x9b19e8'),
    (0x52c008, '0128211e', 'fadd s1, s0, s1'),
    (0x52c00c, 'f02c1a1c', 'ldr s16, =STRETCH'),
    (0x52c010, '2108301e', 'fmul s1, s1, s16'),
    (0x52c014, 'e71b1214', 'b 0x9b2fb0'),
    (0x52ee44, '30bb181c', 'ldr s16, =STRETCH'),
    (0x52ee48, '1110211e', 'fmov s17, #3.0'),
    (0x52ee4c, '100a311e', 'fmul s16, s16, s17'),
    (0x52ee50, '1110201e', 'fmov s17, #2.0'),
    (0x52ee54, '103a311e', 'fsub s16, s16, s17'),
    (0x52ee58, '3009301e', 'fmul s16, s9, s16'),
    (0x52ee5c, '73000014', 'b 0x52f028'),
    (0x52f028, '0038301e', 'fsub s0, s0, s16'),
    (0x52f02c, '042a241e', 'fadd s4, s16, s4'),
    (0x52f030, 'e23a3814', 'b 0x133dbb8'),
    (0x52f384, '3091181c', 'ldr s16, =STRETCH'),
    (0x52f388, '102a301e', 'fadd s16, s16, s16'),
    (0x52f38c, '11102e1e', 'fmov s17, #1.0'),
    (0x52f390, '103a311e', 'fsub s16, s16, s17'),
    (0x52f394, '3009301e', 'fmul s16, s9, s16'),
    (0x52f398, '4238301e', 'fsub s2, s2, s16'),
    (0x52f39c, '2c020014', 'b 0x52fc4c'),
    (0x52fc4c, '052a251e', 'fadd s5, s16, s5'),
    (0x52fc50, 'e4373814', 'b 0x133dbe0'),
]


def _b(pc, to, cond=None):   # b / b.<cond> pc -> to
    if cond is None:
        return (0x14000000 | (((to - pc) // 4) & 0x3ffffff)).to_bytes(4, 'little').hex()
    return (0x54000000 | ((((to - pc) // 4) & 0x7ffff) << 5) | cond).to_bytes(4, 'little').hex()


def _wide_values(a):   # the seven shape words for a picture of shape a (> 16:9); loader.c shape_apply computes the same
    return {'cam': 1 / a, 'squeeze': (16 / 9) / a, 'shift': (1080 * a - 1920) / 2, 'nshift': 0.0, 'fade': a * 9 / 16, 'top': 540.0, 'stretch': a * 9 / 16}


def _wide(cuts):
    import struct
    vals, words, e = _wide_values(_WIDE_DEFAULT), {v: k for k, v in _SHAPE_WORDS.items()}, _WIDE_ENTRY
    swaps = dict(_WIDE_SWAPS)
    swaps.update({0x58f004: _b(0x58f004, e['SIDE']), 0x586354: _b(0x586354, e['PY'], 1), 0x570988: _b(0x570988, e['PX'], 1),
                  0x5caa70: _b(0x5caa70, e['ROOTLEAF'], 1), 0x5caa78: _b(0x5caa78, e['ROOTLEAF'], 1),
                  0x19ce450: _b(0x19ce450, e['VP']),
                  0xa7f144: '0101271e', 0x80edb4: '0101271e', 0x156bf24: '03040c5e', 0xb81c00: '0201271e',   # v37's and v25's 4:3 y scaling off: 16:9 pixels
                  0x4ac4f8: _b(0x4ac4f8, e['WX'], 0), 0x4e3eb8: _b(0x4e3eb8, e['WX'], 0), 0x4b13b8: _b(0x4b13b8, e['WX'], 0),
                  0x4d5928: _b(0x4d5928, e['WX'], 0), 0x4ddfe8: _b(0x4ddfe8, e['WX'], 0)})
    out = []
    for o, orig, new, why in cuts:
        if o in swaps:
            new, why = swaps[o], why + ' (21:9: see _WIDE_SWAPS)'
        elif o in words:
            k = words[o]
            new, why = struct.pack('<f', vals[k]).hex(), f'Screen shape table: {k} (21:9 {vals[k]:g})'
        out.append((o, orig, new, why))
    assert len({c[0] for c in out} & set(swaps)) == len(swaps)
    out += [(0x162fb18, '6028201e', _b(0x162fb18, e['WB']), "21:9: b WB (the battle map's unit info on a unit: its layout x out by the stretch word)"),
            (0x1633fb0, '0128211e', _b(0x1633fb0, e['WH1']), "21:9: b WH1 (the battle map's hold icon N_IconHold: its layout x out by the stretch word)"),
            (0x9b19e4, '0128211e', _b(0x9b19e4, e['WH2']), "21:9: b WH2 (a world point's layout x out by the stretch word)"),
            (0x9b2fac, '0128211e', _b(0x9b2fac, e['WH3']), "21:9: b WH3 (a world point's layout x out by the stretch word)"),
            (0x133dbb0, '0038291e', _b(0x133dbb0, e['WC']), "21:9: b WC (the travel map camera's x inset times (3 x stretch - 2): the map edge stays out of the wider view)"),
            (0x133dbd8, '4238291e', _b(0x133dbd8, e['WZ']), "21:9: b WZ (the travel map camera's depth inset the same, for the map's slanted corners)")]
    caves = [(o, '00000000', w, '21:9: ' + why) for o, w, why in _WIDE_CAVES]
    assert not {o for o, *_ in caves} & {o for o, *_ in out}
    return out + caves


_MAIN = 'db93b0125f4850601d61c3edde012f8e'
_CUTS43 = _shape(_V11 + _SCISSOR43 + _UI_V12 + _UI_V13 + _UI_V14 + _UI_V15 + _UI_V16 + _UI_V17 + _UI_V18 + _UI_V20 + _UI_V21 + _UI_V22 + _UI_V24 + _UI_V25 + _UI_V27 + _UI_V28 + _UI_V30 + _UI_V36 + _UI_V37 + _UI_V38 + _UI_V39)
VARIANT_CUTS = {'43': {_MAIN: _CUTS43}, '219': {_MAIN: _wide(_CUTS43)}}

BINDING = [
    {'what': "Fire Emblem Fortune's Weave native 4:3 variant (VARIANT_CUTS['43']: camera aspect and ui2d pane rules)", 'now': 'build', 'goal': 'unreviewed', 'purpose': 'rendering',
     'why': 'an opt-in variant (Game settings › Aspect ratio) of about 230 words in code caves of this main; each ui2d rule names panes of this build\'s layouts'},
]
