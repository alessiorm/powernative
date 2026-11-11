"""The time step the host hands the game (dm/host/hle_fpslock.c dt_step_tick): the profile key dt_step reaches the host header, and the two words the host swaps are the frame
timer's clamp and fmov s0, s3, no game files."""
import re
import sys
import unittest
from pathlib import Path

import capstone

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'dm/games'))
import game


def word(name):
    return int(re.search(rf'#define {name} (0x[0-9a-f]+)u', (ROOT / 'dm/host/hle_fpslock.c').read_text(encoding='utf-8')).group(1), 16)


def dis(w):
    i = next(capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM).disasm(w.to_bytes(4, 'little'), 0))
    return f'{i.mnemonic} {i.op_str}'


class DtStep(unittest.TestCase):
    def test_words(self):
        self.assertEqual(dis(word('DTSTEP_ORIG')), 'fcsel s0, s3, s0, gt')
        self.assertEqual(dis(word('DTSTEP_NEW')), 'fmov s0, s3')

    def test_header(self):
        h = game.header_one(game.load('01008CF01BAAC000'))
        self.assertIn('#define DM_GAME_DT_STEP {{"9f221e1afa65ba5443e955158ab97da8", 0x35700c, 0x34cad94, 0x34cada8}}', h)
        self.assertIn('#define DM_GAME_NDT_STEP 1', h)
        self.assertIn('#define DM_GAME_NDT_STEP 0', game.header_one(game.load('040074A01BF12000')))   # no key: no row


if __name__ == '__main__':
    unittest.main()
