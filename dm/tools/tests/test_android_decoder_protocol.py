"""The Android archive decoder uses the bound service socket."""
import io
import os
import sys
import unittest
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/gfx/tools'))
_had = os.environ.get('DM_GAME'); os.environ['DM_GAME'] = '01007BB017812000'   # shader_split loads a profile at import; other tests expect no default game
import shader_split as ss
if _had is None: del os.environ['DM_GAME']
else: os.environ['DM_GAME'] = _had


class DecoderProtocol(unittest.TestCase):
    def test_android_decoder_uses_borrowed_stream_and_rejects_a_short_answer(self):
        import struct

        request = mock.Mock(wraps=io.BytesIO())
        response = io.BytesIO(struct.pack('<Q', 3) + b'raw' + struct.pack('<Q', 3) + b'r')
        with mock.patch.object(ss, '_OODLE', None), \
             mock.patch.dict(os.environ, DM_OODLE_ANDROID_FD='12', DM_OODLE_ANDROID_LOG='decoder.log'), \
             mock.patch.object(ss.os, 'fdopen', side_effect=(request, response)) as open_fd, \
             mock.patch.object(ss.subprocess, 'Popen') as spawn:
            self.assertEqual(ss.oodle_ask(b'input', 3), (b'raw', False))
            self.assertEqual(ss.oodle_ask(b'output', 3), (None, True))
            written = b''.join(call.args[0] for call in request.write.call_args_list)
            self.assertEqual(written, struct.pack('<QQ', 5, 3) + b'input'
                             + struct.pack('<QQ', 6, 3) + b'output')
            request.close.assert_called_once_with()
            self.assertTrue(response.closed)
            self.assertEqual(open_fd.call_args_list, [mock.call(12, 'wb', closefd=False),
                                                      mock.call(12, 'rb', closefd=False)])
            spawn.assert_not_called()


if __name__ == '__main__':
    unittest.main()
