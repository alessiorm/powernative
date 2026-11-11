"""The time step cap the host lifts (dm/host/hle_fpslock.c dt_cap_tick): the profile key dt_cap reaches the host header, and the two words the host swaps are the load it expects
and fmov s3, #0.125, no game files."""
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


class DtCap(unittest.TestCase):
    def test_words(self):
        self.assertEqual(dis(word('DTCAP_ORIG')), 'ldr s3, [x11, #0xd94]')
        self.assertEqual(dis(word('DTCAP_NEW')), 'fmov s3, #0.12500000')

    def test_header(self):
        h = game.header_one(game.load('01008CF01BAAC000'))
        self.assertIn('#define DM_GAME_DT_CAP {{"9f221e1afa65ba5443e955158ab97da8", 0x356fa8}}', h)
        self.assertIn('#define DM_GAME_NDT_CAP 1', h)
        self.assertIn('#define DM_GAME_NDT_CAP 0', game.header_one(game.load('040074A01BF12000')))   # no key: no row


if __name__ == '__main__':
    unittest.main()
