"""Synthetic decode stamp invalidation for loose and image-backed Unreal assets."""
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'scripts'))
import build_ipa_from_nsp as pack


class UnrealStamp(unittest.TestCase):
    def test_changed_decode_inputs_invalidate_stamp(self):
        with tempfile.TemporaryDirectory() as temp:
            d = Path(temp)
            rom = d / 'RomFS'
            rom.mkdir()
            (d / 'ExeFS').mkdir()
            files = [rom / 'content.pak', rom / 'container.utoc', rom / 'container_s1.ucas',
                     rom / 'Manifest_Win.txt', d / 'ExeFS/main']
            for path in files:
                path.write_bytes(b'old')
            stamp = pack.ue_stamp(d, REPO)
            self.assertEqual(stamp, pack.ue_stamp(d, REPO))
            for path in files:
                replacement = path.with_suffix('.new')
                replacement.write_bytes(b'new')
                replacement.replace(path)
                updated = pack.ue_stamp(d, REPO)
                self.assertNotEqual(stamp, updated)
                stamp = updated
