"""Rejected streams with a zero prefix have a different remedy from decoder failures."""
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'dm/gfx/tools'))
import shader_split


class EmptyBlocks(unittest.TestCase):
    def test_refused_stream(self):
        with patch.object(shader_split, '_OODLE', None):
            for block in (bytes(40), bytes(16) + b'x', bytes(3)):
                with self.assertRaisesRegex(SystemExit, 'the game file is damaged: a compressed block'):
                    shader_split.oodle_red(block, 64)
            for block in (b'', bytes(15) + b'x', b'x' + bytes(40)):
                with self.assertRaisesRegex(SystemExit, 'pyooz failed'):
                    shader_split.oodle_red(block, 64)

    def test_prepare_diagnosis(self):
        source = (ROOT / 'android/app/src/ondevice/java/dev/nxnative/android/PackService.java').read_text()
        start = source.index('PrepareText.damagedContainer')
        end = source.index('R.string.prepare_decoder_failed', start)
        self.assertIn('R.string.prepare_empty_block', source[start:end])
        self.assertIn('PrepareText.FIX_NONE', source[start:end])
