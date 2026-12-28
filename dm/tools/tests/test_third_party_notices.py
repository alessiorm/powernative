"""Check the Android notice against tracked dependency directories."""
from pathlib import Path
import re
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[3]
VERIFY_ONLY = {'flip'}  # Image comparisons in dm/verify/gfxq.


def unlisted(names, links):
    return names - VERIFY_ONLY - {link.split('/')[0] for link in links}


class Notices(unittest.TestCase):
    def test_dependency_links(self):
        files = subprocess.check_output(
            ['git', 'ls-files', '-z', '--', 'dm/third_party'], cwd=ROOT, text=True)
        names = {path.split('/')[2] for path in files.split('\0') if path.count('/') >= 3}
        notice = (ROOT / 'android/NOTICE.md').read_text(encoding='utf-8')
        links = re.findall(r'\]\(\.\./dm/third_party/([^)#]+)', notice)
        self.assertTrue(VERIFY_ONLY <= names)
        self.assertEqual(set(), unlisted(names, links))
    def test_local_notice_links(self):
        path = ROOT / 'android/NOTICE.md'
        for link in re.findall(r'\]\(([^)#]+)', path.read_text(encoding='utf-8')):
            if '://' not in link:
                self.assertTrue((path.parent / link).is_file(), link)

    def test_validator_sources_match_build_default(self):
        script = ROOT / 'dm/gfx/tools/dmsh_xlate_android/build_spirv_tools.sh'
        tag = re.search(r'TAG=\$\{2:-(vulkan-sdk-[\d.]+)\}', script.read_text(encoding='utf-8'))
        self.assertIsNotNone(tag)
        notice = (ROOT / 'android/NOTICE.md').read_text(encoding='utf-8')
        for project in ('SPIRV-Tools', 'SPIRV-Headers'):
            url = f'https://github.com/KhronosGroup/{project}'
            self.assertIn(f']({url}/tree/{tag[1]})', notice)
            self.assertIn(f']({url}/blob/{tag[1]}/LICENSE)', notice)

    def test_new_dependency_requires_credit(self):
        self.assertEqual({'newlib'}, unlisted({'newlib', 'flip'}, ['newlib2/LICENSE']))
