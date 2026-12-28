"""Pack ownership for on-device jobs shared by release and test applications."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class JobOwner(unittest.TestCase):
    def test_android_data_owner(self):
        src = Path(__file__).resolve().parents[3] / 'android/app/src'
        with tempfile.TemporaryDirectory() as out:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', out,
                            src / 'ondevice/java/dev/nxnative/android/OtherApp.java',
                            src / 'jvmtest/java/dev/nxnative/android/OtherAppJvmTest.java'], check=True)
            subprocess.run(['java', '-cp', out, 'dev.nxnative.android.OtherAppJvmTest'], check=True)


class JobNamesItsApp(unittest.TestCase):
    def test_written_and_checked(self):   # every new job names the app that made it, and every read of a job.json checks it
        src = (Path(__file__).resolve().parents[3] / 'android/app/src/ondevice/java/dev/nxnative/android/Job.java').read_text(encoding='utf-8')
        create = src[src.index('static Job create(DumpCheck.Result r, File appPack, boolean codeOnly)'):src.index('static Job adopt(')]
        self.assertIn('.put("app", BuildConfig.APPLICATION_ID)', create)
        read = src[src.index('static Job read(File f)'):src.index('static Job of(File f, String json)')]
        self.assertIn('OtherApp.foreignJob(o.optString("app"), o.optString("state"), o.optString("pack"), o.optString("work"), BuildConfig.APPLICATION_ID)', read)
        self.assertLess(read.index('OtherApp.foreignJob('), read.index('new Job(f, o)'))
        self.assertIn('static Job read(File f) throws IOException { return read(f, false); }', read)

    def test_looking_ignores_the_owner(self):   # a game must not start on a pack another app is rewriting, and only these two places may read another app's job
        src = Path(__file__).resolve().parents[3] / 'android/app/src'
        users = {f.name: f.read_text(encoding='utf-8').count('Job.look(') for d in ('main', 'ondevice') for f in (src / d).rglob('*.java')}
        self.assertEqual({k: n for k, n in users.items() if n}, {'PackCheck.java': 1, 'PackUi.java': 1})
        check = (src / 'main/java/dev/nxnative/android/PackCheck.java').read_text(encoding='utf-8')
        self.assertIn('Job.look(f)', check[check.index('static Job rewriting('):check.index('static String build(')])


if __name__ == '__main__':
    unittest.main()
