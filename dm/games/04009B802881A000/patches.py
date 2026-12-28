# Mewgenics, Switch 2 (04009B802881A000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's
# NSO build ID ("Registered patches" there).

# main 2b5b50dd: game time at real speed at every frame limit, 60 included (dm/host/android/mewg_clock.c). The frame-time function main+0xaf13e0 (called once a frame from the main
# loop at 0xa41508; its result, through 0xaf14d0, feeds the update accumulator +0xc28) snaps each frame to whole periods of its vsync clock's rate (main+0x140b510: +0 now, +8 rate
# 60.0, +0x10 snap flag 1, both set by its init at 0xaf1540..0xaf154c), and nothing ever writes the clock's "now": every frame is 1/60 s of game time, so the game runs at
# fps / 60 of real speed. One observation gate on the function's first read of the clock (ldrb w10,[x9,#0x10], x9 the clock just loaded from its GOT slot main+0x137fb18), before
# any of its fields is read: the host writes the rate there (1 / the real time since the last frame), so the game's own path gives that frame its real length. The original word
# is position independent and checked by the rewriter
_MEWG_CLOCK = 67   # OBS_MEWG_CLOCK in dm/host/dm.h

# main 2b5b50dd: less memory with the launcher's RAM saver (dm/host/android/mewg_ram.c; off, each gate returns after one test). The game reads its 44 boot files into one load
# buffer, unpacks each into a block of its own, parses them all afterwards on three threads and frees the blocks. Sites 0 to 2 are where a file is unpacked, where a parsed block is
# about to be freed and where a bitmap has been copied out. Sites 3 to 5 let the host have each file parsed right after its unpack: the loader's flag (w3, set one word before) and
# the job loop's count (w8, loaded one word before and tested one word after, on both paths) are 0 there, so no game word is changed
_MEWG_RAM = 68   # OBS_MEWG_RAM in dm/host/dm.h; the site in the bits from 8 up
OBS = {
  '2b5b50dd34e74ff21c7488a7507523bd': [
    (0xaf13ec, _MEWG_CLOCK, '3940412a', "frame-time function main+0xaf13e0: the snap flag's load (ldrb w10,[x9,#0x10]); x9 the vsync clock (+0 now, +8 rate, +0x10 flag), "
     "the timer (+0 output, +8 frequency, +0x10 prev, +0x18 error) at x9 - 0x38"),
    (0xaac7a8, _MEWG_RAM | 0 << 8, 'aa0003f6', "Flash loader: a file unpacked (mov x22,x0); x0 the block, [x29-0x18] its size, *x24 the load buffer, w21 the packed bytes, w23 its size"),
    (0xaae480, _MEWG_RAM | 1 << 8, 'aa1303e0', "Flash parser: done, the block about to be freed (mov x0,x19); x8 the block, [x19+4] its size"),
    (0xab1d58, _MEWG_RAM | 2 << 8, '52800028', "Flash parser: a bitmap copied out (mov w8,#1); [x20+0x20] its block, w21 its size"),
    (0xa48ae0, _MEWG_RAM | 3 << 8, 'aa1303e0', "boot loop: the call of the loader (mov x0,x19); w3 the parse-later flag"),
    (0xa48b98, _MEWG_RAM | 4 << 8, 'f90027e0', "boot loop: the parse jobs (str x0,[sp,#0x48]); w8 the number of files, tested by the next word"),
    (0xa48be0, _MEWG_RAM | 5 << 8, 'f90027e0', "boot loop: the parse jobs on the other path (str x0,[sp,#0x48]); w8 the number of files, tested by the next word"),
  ],
}
BINDING = [
    {'what': "game clock: the frame-time function's vsync rate written from real time each frame, so the game runs at real speed at every frame limit", 'now': 'build',
     'goal': 'game', 'purpose': 'frame rate',
     'why': "the clock, the timer and the frame-time function are the game's own code and data at fixed addresses of this build; the game takes no setting that feeds the clock real time",
     'blocked': 'one build on hand; the function could be found by fingerprint (the 208 bytes 0xaf13f8..0xaf14c8: fmov d1,#0.75, scvtf d1,x14,#2 and the unsigned csinc after fcvtas)'},
    {'what': "RAM saver: the load buffer and the freed blocks dropped, each file parsed right after its unpack, bitmaps in a file, the rest of the heap paged out", 'now': 'build',
     'goal': 'game', 'purpose': 'memory',
     'why': "the Flash loader, its parser and the boot loop are the game's own code at fixed addresses of this build; the game has no setting for them",
     'blocked': 'one build on hand'},
]
