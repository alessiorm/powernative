"""Android shader package output keeps the same records with bounded open writers."""
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[2] / 'gfx' / 'tools'
sys.path.insert(0, str(TOOLS))
with patch.dict(os.environ, {'DM_GAME': '040074A01BF12000'}):
    import shader_split


class PackageWriters(unittest.TestCase):
    def test_writers_close_before_the_next_source_group(self):
        keys = {}
        rows = []
        for g in ('assets-a', 'assets-b', 'assets-c'):
            for i, stage in enumerate(('vs', 'ps', 'vs')):
                where = f'{g}/{i}'
                k = str(len(keys))
                name = f'{stage}_{g}.bin'
                keys[k] = (where, stage, b'control', k.encode(), (None, None, i != 2))
                rows.append((name, i, stage, k, where))
        opened = []
        real_open = open

        def track(path, mode):
            fh = real_open(path, mode)
            opened.append(fh)
            self.assertLessEqual(sum(not f.closed for f in opened), 2)
            return fh

        with tempfile.TemporaryDirectory() as d:
            with patch.object(shader_split, 'group', side_effect=lambda where: where.split('/')[0]), patch.object(shader_split, 'open', side_effect=track):
                kept = shader_split.write_package_records(d, keys, rows, list(keys))
            self.assertEqual(kept, 6)
            self.assertEqual((Path(d) / 'vs_assets-a.bin').read_bytes(), shader_split.package_record(b'control', b'0') + shader_split.EMPTY_RECORD)
        self.assertTrue(all(f.closed for f in opened))
