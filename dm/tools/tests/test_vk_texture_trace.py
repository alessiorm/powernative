"""Frame comparisons must distinguish missing observations from a changed binding."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from vk_texture_trace import transitions


def frame(n, *serials):
    prefix = f'[dm] [vk] texture trace frame {n}'
    return [prefix] + [f'{prefix} stage 5 shader ab binding 2[0] storage tid 7 serial {s} 64x36x96'
                       for s in serials]


class Trace(unittest.TestCase):
    def test_rebind_and_missing(self):
        rows = list(transitions(frame(3, 10, 11) + frame(4, 11, 10, 11) + frame(5, 12) + frame(6)))
        self.assertEqual([r['frame'] for r in rows], [3, 3, 5, 6])
        self.assertEqual(rows[2]['before'], [(7, 10, '64x36x96'), (7, 11, '64x36x96')])
        self.assertEqual(rows[2]['after'], [(7, 12, '64x36x96')])
        self.assertEqual(rows[3]['after'], [])

    def test_incomplete_frames(self):
        rows = list(transitions(frame(1, 4) + frame(2) + ['texture trace frame 2 truncated']
                                + frame(3, 6) + frame(7)))
        self.assertEqual([r['frame'] for r in rows if r.get('baseline')], [1, 3, 7])
        self.assertEqual(rows[2], dict(frame=2, truncated=True))
        self.assertFalse(any(r.get('before') for r in rows))

    def test_bad_trace(self):
        for lines in ([], frame(2, 1)[1:], frame(2) + ['texture trace frame 2 stage 5']):
            with self.assertRaises(ValueError):
                list(transitions(lines))
