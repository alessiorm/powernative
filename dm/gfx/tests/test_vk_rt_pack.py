"""Vulkan direct triangle variants and physical address lowering."""
import json
from pathlib import Path
import tempfile
import unittest
from types import SimpleNamespace

from test_dmsh_rt_build import record
from test_dmsh_rt_package import write_rt_modules
from vk_rt_pack import current_manifests, lower_pointers, package, specialize


class RayPrograms(unittest.TestCase):
    def test_exact_program_combinations(self):
        modules = {}
        for i, kind in enumerate([0, 0, 7, 8], 1):
            item, _ = record(i, entries=(((f'entry{i}',), kind, 32),))
            modules[f'{i:016x}'] = ('example', 'rt', item['control'], item['code'], None)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            dest = root / 'variants'
            write_rt_modules(folder, modules)
            self.assertEqual(specialize(root, dest), 2)
            jobs = json.loads((dest / 'jobs.json').read_text())
            keys = []
            for job in jobs:
                manifest = json.loads((dest / (job['key'] + '.manifest')).read_text())
                keys.append(tuple(int(m['key'], 16) for m in manifest['modules']))
                self.assertEqual(manifest['rt'], job['rt'])
                self.assertEqual(manifest['code_bytes'], (dest / job['code']).stat().st_size)
            self.assertEqual(sorted(keys), [(1, 3, 4), (2, 3, 4)])
            # A stale manifest can keep the same entry IDs while changing
            # which guest modules the compiled program claims to implement.
            manifest['modules'][0]['metadata_sha256'] = '00' * 32
            variant = dest / (job['key'] + '.manifest')
            variant.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, 'manifest does not match'):
                package(variant, dest, dest, None)
            (dest / 'rt_stale.manifest').touch()
            self.assertEqual(len(current_manifests(dest)), 2)
            (dest / 'jobs.json').write_text(json.dumps(jobs * 2))
            with self.assertRaisesRegex(ValueError, 'distinct'):
                current_manifests(dest)
            index = root / 'rt_modules.tsv'
            rows = index.read_text()
            index.write_text(rows.replace('0000000000000002', '0000000000000001'))
            with self.assertRaisesRegex(ValueError, 'duplicate RT module'):
                specialize(root, dest)
            index.write_text(rows)
            path = root / 'rt_modules.bin'
            data = path.read_bytes()
            path.write_bytes(data + b'X')
            with self.assertRaisesRegex(ValueError, 'unindexed'):
                specialize(root, dest)
            path.write_bytes(data[:48])
            with self.assertRaisesRegex(ValueError, 'inconsistent'):
                specialize(root, dest)
            path.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
            with self.assertRaisesRegex(ValueError, 'hash mismatch'):
                specialize(root, dest)
            path.write_bytes(path.read_bytes()[:-1])
            with self.assertRaisesRegex(ValueError, 'truncated'):
                specialize(root, dest)

    def test_physical_pointer_from_word_pair(self):
        types = {1: [21, 1, 32, 0], 2: [23, 2, 1, 2], 3: [21, 3, 64, 0]}
        ins = [[17, 11], *types.values(), [80, 2, 7, 5, 6], [124, 3, 8, 7], [120, 4, 9, 8]]
        m = SimpleNamespace(types=types, ins=ins, index=lambda: None)
        lower_pointers(m)
        self.assertEqual(m.ins[-1], [4 << 16 | 124, 4, 9, 7])
        self.assertNotIn([17, 11], m.ins)
        self.assertNotIn(types[3], m.ins)
        m.ins = ins + [[128, 3, 10, 8, 8]]
        with self.assertRaisesRegex(ValueError, '64-bit arithmetic'):
            lower_pointers(m)
