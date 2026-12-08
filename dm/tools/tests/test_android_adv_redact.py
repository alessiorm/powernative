"""[adv] log lines of the launcher (AdvancedSettings.notes with android/app/src/jvmtest's AdvRedactJvmTest): a DM_ line of env.txt or Extra environment keeps its key
and shows its value only when it is in the switch's closed grammar (the Advanced table's choices or range, a short allowlist); anything else, plain words included,
becomes a placeholder, and no line break forges a record. Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
JAVA = REPO / 'android/app/src/main/java/dev/nxnative/android'
SRC = [JAVA / 'AdvancedSettings.java', JAVA / 'AdvancedTable.java', JAVA / 'Streams.java']
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/AdvRedactJvmTest.java'

STUBS = {
    'android/content/res/AssetManager.java': (
        'package android.content.res;\n'
        'import java.io.*;\n'
        'public class AssetManager { public InputStream open(String f) throws IOException {\n'
        '  String t = System.getProperty("stub.asset." + f);\n'
        '  if (t == null) throw new IOException("stub");\n'
        '  return new ByteArrayInputStream(t.getBytes(java.nio.charset.StandardCharsets.UTF_8)); } }\n'
    ),
    'android/content/Context.java': (
        'package android.content;\n'
        'import android.content.res.AssetManager;\n'
        'public class Context { public AssetManager getAssets() { return new AssetManager(); } }\n'
    ),
    'android/content/SharedPreferences.java': (
        'package android.content;\n'
        'import java.util.*;\n'
        'public interface SharedPreferences {\n'
        '  String getString(String k, String d);\n'
        '  Map<String, ?> getAll();\n'
        '  Editor edit();\n'
        '  interface Editor { Editor putString(String k, String v); Editor remove(String k); boolean commit(); }\n'
        '}\n'
    ),
    'dev/nxnative/android/Prefs.java': (
        'package dev.nxnative.android;\n'
        'import java.util.*;\n'
        'final class Prefs {\n'
        '  static final Map<String, String> M = new HashMap<>();\n'
        '  static String gameKey(String k, String id) { return k + "@" + id; }\n'
        '  static android.content.SharedPreferences of(android.content.Context c) { return new android.content.SharedPreferences() {\n'
        '    public String getString(String k, String d) { return M.getOrDefault(k, d); }\n'
        '    public Map<String, ?> getAll() { return new HashMap<>(M); }\n'
        '    public Editor edit() { return new Editor() {\n'
        '      public Editor putString(String k, String v) { M.put(k, v); return this; }\n'
        '      public Editor remove(String k) { M.remove(k); return this; }\n'
        '      public boolean commit() { return true; }\n'
        '    }; }\n'
        '  }; }\n'
        '}\n'
    ),
}


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class AdvRedactJvm(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            for rel, text in STUBS.items():
                p = t / 'stub' / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text(text, encoding='utf-8')
            r = subprocess.run(
                ['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', str(t / 'classes'),
                 *map(str, SRC), str(TEST), *map(str, (t / 'stub').rglob('*.java'))],
                capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(
                ['java', '-Dstdout.encoding=UTF-8', '-cp', str(t / 'classes'), 'dev.nxnative.android.AdvRedactJvmTest'],
                capture_output=True, text=True, encoding='utf-8')
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()
