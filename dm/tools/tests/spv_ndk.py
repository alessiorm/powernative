"""The Android NDK for the SPIR-V patcher tests (test_spv_*.py): where it is, the host's tool folder and executable suffix, and the repository. From droidnative's
test_spv_readonly.py (6bbfcc20), whose spv_readonly.h this tree does not have."""
import os
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]


def ndk():
    for c in (os.environ.get('ANDROID_NDK_ROOT'), REPO.parent / 'android-ndk-r30', *(Path(s) / 'ndk' for s in (os.environ.get('ANDROID_HOME'), os.environ.get('ANDROID_SDK_ROOT'),
              Path(os.environ.get('LOCALAPPDATA', '')) / 'Android' / 'Sdk') if s)):
        if c and Path(c).is_dir():
            vs = sorted(Path(c).iterdir()) if not (Path(c) / 'shader-tools').is_dir() else [Path(c)]
            for v in reversed(vs):
                if (v / 'shader-tools').is_dir(): return v
    return None


NDK = ndk()
HOST = 'windows-x86_64' if os.name == 'nt' else 'linux-x86_64' if os.uname().sysname == 'Linux' else 'darwin-x86_64'
EXE = '.exe' if os.name == 'nt' else ''
