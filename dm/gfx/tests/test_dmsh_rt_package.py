from pathlib import Path
import json
import tempfile
import unittest

from test_dmsh_rt_build import record
import os
from unittest.mock import patch

with patch.dict(os.environ, DM_GAME='0400965017338001'):
    from shader_split import write_rt_modules


class RtPackage(unittest.TestCase):
    def test_portable_jobs_and_resplit(self):
        modules = {}
        for key in (2, 1):
            item, _ = record(key, fingerprint=bytes([key]) * 16)
            modules[f'{key:016x}'] = ('example', 'rt', item['control'], item['code'], None)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            write_rt_modules(folder, modules)
            jobs = sorted(root.glob('rt_*.json'))
            self.assertEqual(len(jobs), 2)
            for path in jobs:
                job, = json.loads(path.read_text())
                self.assertEqual(job['code'], path.with_suffix('.code').name)
                self.assertEqual(len((root / job['code']).read_bytes()), 64)
                self.assertTrue(path.with_suffix('.manifest').is_file())
                self.assertEqual(len(job['rt']['entries']), 2)
            write_rt_modules(folder, {})
            self.assertFalse(list(root.glob('rt_*')))
