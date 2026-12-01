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
    def test_child_builds_its_library_in_process_with_its_own_results(self):
        with tempfile.TemporaryDirectory() as path:
            root = Path(path)
            work, pack = root / 'work', root / 'pack'
            profile = SimpleNamespace(id='010049900F546002', dir=root / 'profile')
            args = SimpleNamespace(program=2, in_process=True, optional_shaders=False, shader_cache=None,
                                   shader_pkg=None, shader_python=None, J=1)

            def split(*unused):
                pkg = work / 'android-shaders/pkg'
                pkg.mkdir(parents=True)
                (pkg / 'ps.bin').write_bytes(b'shader input')

            def build(script, argv, env, log):
                self.assertEqual(script, pack_android.VK_BUILD)
                self.assertEqual(env['DM_GAME'], profile.id)
                self.assertEqual(env['DMSH_VK_RESULTS'], str(work / 'android-shaders/work/results'))
                lib = Path(argv[3]) / 'v-test'
                lib.mkdir(parents=True)
                (lib / pack_android.VK_LIB).write_bytes(b'shader library')
                (lib / pack_android.dmsh_chain.STAMP).write_text('fixture')
                return 0

            with mock.patch.dict(pack_android.os.environ, {
                    'XLATE': 'libdmsh_xlate.so', 'SPIRV_VAL': 'libSPIRV-Tools-shared.so',
                    'DMSH_VK_RESULTS': 'parent-results',
                }), mock.patch.object(pack_android, 'require_shaders'), \
                mock.patch.object(pack_android, 'no_nvn_shaders', return_value=False), \
                mock.patch.object(pack_android, 'vk_chain', return_value='test'), \
                mock.patch.object(pack_android, 'library_current', side_effect=lambda lib, _: lib.is_dir()), \
                mock.patch.object(pack_android, 'absent_optional', return_value=[]), \
                mock.patch.object(pack_android, 'split_shaders', side_effect=split), \
                mock.patch.object(pack_android, 'run_in_process', side_effect=build), \
                mock.patch.object(pack_android.dmsh_chain, 'inputs', return_value='fixture'), \
                mock.patch.object(pack_android.subprocess, 'run') as spawn:
                pack_android.pack_shaders(args, profile, work, pack, root / 'version')
                spawn.assert_not_called()
            self.assertEqual((pack / 'shaders/v-test' / pack_android.VK_LIB).read_bytes(), b'shader library')

    def test_in_process_packs_children_even_when_parent_keeps_code(self):
        with tempfile.TemporaryDirectory() as path:
            work = Path(path)
            args = SimpleNamespace(in_process=True, keep_code=True, j=1, J=1,
                                   shader_python=None, no_shaders=False,
                                   optional_shaders=False, made_by=None)
            profile = mock.Mock()
            profile.pairs.return_value = [('2', '010049900F546002')]
            with mock.patch.object(pack_android.pack_dump, 'program_dir', return_value=(0, work)), \
                 mock.patch.object(pack_android, 'run_in_process', return_value=0) as run, \
                 mock.patch.object(pack_android.subprocess, 'run') as spawn:
                self.assertEqual(pack_android.pack_programs(args, work, work, work, profile), [(2, 'p2')])
            child_args = run.call_args.args[1]
            self.assertIn('--in-process', child_args)
            self.assertNotIn('--keep-code', child_args)
            self.assertNotIn('--no-shaders', child_args)
            spawn.assert_not_called()


if __name__ == '__main__':
    unittest.main()
