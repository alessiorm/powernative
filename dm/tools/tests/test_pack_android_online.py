"""Android pack support files and subprograms that use runtime Vulkan shaders."""
from pathlib import Path
from types import SimpleNamespace
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'scripts'))
import pack_android


class AndroidWiring(unittest.TestCase):
    def test_pack_online_seeds_delivery_file_from_romfs(self):
        with tempfile.TemporaryDirectory() as path:
            root = Path(path)
            romfs, profile_dir, out = (root / part for part in ('romfs', 'profile', 'out'))
            for directory in (romfs, profile_dir, out):
                directory.mkdir()
            (romfs / 'seed.bin').write_bytes(b'game data')
            (profile_dir / 'online_http.tsv').write_text('fixture', encoding='utf-8')
            profile = SimpleNamespace(dir=profile_dir,
                                      get={'online_hosts': 'game.example', 'bcat_seed': 'seed.bin=Data/file.bin'}.get,
                                      pairs=lambda key: [('seed.bin', 'Data/file.bin')])
            pack_android.place_online(profile, romfs, out)
            self.assertEqual((out / 'online_hosts.txt').read_text(encoding='ascii'), 'game.example\n')
            self.assertEqual((out / 'online_http.tsv').read_text(encoding='utf-8'), 'fixture')
            self.assertEqual((out / 'bcat/Data/file.bin').read_bytes(), b'game data')


if __name__ == '__main__':
    unittest.main()
