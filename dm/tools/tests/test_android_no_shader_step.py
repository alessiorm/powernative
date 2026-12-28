"""Prepare for a game with no NVN shaders (android/SHADERS.md "Prepare without shaders"): a profile whose shader map has no rows, that says the game has no NVN shaders
and names no shader_groups gets no shaders step. build.gradle's noShaderStepOf puts the flag in the profile line (Profile.noShaderStep), the launcher offers no shader
build for it and every job of it is code only (Job), and shader_split.py has nothing to split for it. The rule runs on made-up profiles; the profile line's column is
read from build.gradle. The JVM part is skipped without a JDK."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'scripts'))
import pack_android   # noqa: E402

MAIN = REPO / 'android/app/src/main/java/dev/nxnative/android'
OD = REPO / 'android/app/src/ondevice/java/dev/nxnative/android'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/NoShaderStepJvmTest.java'
MAP_HEAD = 'package\tindex\tstage\tdm_ctl_sha16\tsource\n'


def no_shader_step(g):
    """build.gradle noShaderStepOf in Python: a shader_map.tsv with no rows, no shader_groups row, and the profile's word that the game has no NVN shaders"""
    m = g.dir / 'shader_map.tsv'
    return m.is_file() and not pack_android.map_keys(m) and not g.values('shader_groups') and pack_android.no_nvn_shaders(g)


def profile_columns():
    """The profile line's columns as build.gradle's nxProfiles lists them (Profile.parse reads column i as c[i])"""
    s = (REPO / 'android/app/build.gradle').read_text(encoding='utf-8')
    body = s[s.index('def nxProfiles'):]
    body = body[body.index('[') + 1:body.index("].join('\\\\t')")]
    cols, depth, cur = [], 0, ''
    for ch in body:
        if ch in '([': depth += 1
        elif ch in ')]': depth -= 1
        if ch == ',' and depth == 0: cols.append(cur.strip()); cur = ''
        else: cur += ch
    return cols + [cur.strip()]


def column():
    return profile_columns().index('noShaderStepOf(g)')


class Rule(unittest.TestCase):
    IDS = ('FFFF000000000011', 'FFFF000000000012', 'FFFF000000000013', 'FFFF000000000014', 'FFFF000000000015')

    def profile(self, root, tid, rows, map_rows='', files=()):
        d = root / tid
        d.mkdir()
        (d / 'game.tsv').write_text(f'title_id\t{tid}\nname\tTest {tid}\n' + rows, encoding='utf-8')
        (d / 'shader_map.tsv').write_text(MAP_HEAD + map_rows, encoding='utf-8')
        for f in files: (d / f).write_text('', encoding='utf-8')

    def test_made_up_profiles(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        a, b, c, d, e = self.IDS
        self.profile(root, a, 'shader_note\tTest has no NVN shaders (the Vulkan layer)\n')
        self.profile(root, b, 'shader_note\tTest shaders\n', files=('vk_capture.tsv',))
        self.profile(root, c, 'shader_note\tTest has no NVN shaders\nshader_groups\t/Shader/=shader\n')
        self.profile(root, d, 'shader_note\tTest has no NVN shaders\n', map_rows='a.bin\t0\tvertex\t0123456789abcdef\tShader/a.bnsh\n')
        self.profile(root, e, 'shader_note\tTest shaders (provisional profile)\n')
        self.enterContext(mock.patch.dict(os.environ, {'DM_GAMES_DIR': str(root)}))
        got = {tid: no_shader_step(pack_android.game.load(tid)) for tid in self.IDS}
        self.assertEqual(got, {a: True,    # says it has no NVN shaders
                               b: True,    # lists the shaders captured from a run instead
                               c: False,   # names shader_groups
                               d: False,   # its map has rows
                               e: False})  # says nothing: the split must still stop on it

    def test_the_repository_profiles_keep_the_rule(self):
        for d in sorted((REPO / 'dm/games').iterdir()):
            if not (d / 'game.tsv').is_file(): continue
            g = pack_android.game.load(d.name)
            if g.values('shader_groups'): self.assertFalse(no_shader_step(g), f'{g.id}: a profile with shader_groups keeps its shaders step')
            if no_shader_step(g): self.assertEqual(pack_android.map_keys(g.dir / 'shader_map.tsv'), set(), g.id)

    def test_gradle_writes_the_flag_and_the_launcher_reads_it(self):
        s = (REPO / 'android/app/build.gradle').read_text(encoding='utf-8')
        rule = s[s.index('def noShaderStepOf'):s.index('def nxProfiles')]
        for part in ("shaderKeysOf(game).isEmpty()", "tsvRows(game, 'shader_groups').isEmpty()", "contains('no nvn shaders')", "'vk_capture.tsv', 'gl_capture.tsv'"):
            self.assertIn(part, rule)
        n = column()
        self.assertIn(f'p.noShaderStep = c.length > {n} && c[{n}].equals("1");', (MAIN / 'Profile.java').read_text(encoding='utf-8'))


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class ProfileFlagJvm(unittest.TestCase):
    def test_flag(self):
        tabs = column() - 4   # the stub lines fill columns 0..4; the flag goes in its own column
        stub = ('package dev.nxnative.android;\n'
                'public final class BuildConfig {\n'
                f'    public static final String NX_PROFILES = "0400FFFF00000001\\tFlagged\\t0\\tunknown\\t0 main=aa" + "\\t".repeat({tabs}) + "1"\n'
                f'            + "\\n0400FFFF00000002\\tColumn empty\\t22852\\tabcdef012345\\t458752 main=aa" + "\\t".repeat({tabs})\n'
                '            + "\\n0400FFFF00000003\\tLine before the column\\t0\\tunknown\\t";\n'
                '    public static final String NX_DMSH_VK_CHAIN = "c0ffee000001", NX_DMSH_VK_ABI = "abc123abc123", NX_DMSH_VK_ABI_COMPAT = "", NX_DMSH_VK_ABI_SAME = "";\n'
                '}\n')
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / 'stub').mkdir()
            (d / 'stub/BuildConfig.java').write_text(stub)
            srcs = [MAIN / f'{n}.java' for n in ('Words', 'Profile', 'ShaderLibs')]
            r = subprocess.run(['javac', '-Xlint:all,-try', '-Werror', '-d', str(d / 'classes'), *map(str, srcs), str(TEST), str(d / 'stub/BuildConfig.java')],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-cp', str(d / 'classes'), 'dev.nxnative.android.NoShaderStepJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


class Wiring(unittest.TestCase):
    def test_every_job_of_such_a_game_is_code_only(self):
        s = (OD / 'Job.java').read_text(encoding='utf-8')
        self.assertIn('if (codeOnly || ShaderLibs.noShaderStep(r.titleId)) j.codeOnly(true);', s)   # create
        self.assertIn('if (ShaderLibs.noShaderStep(r.titleId)) shaders = false;', s)   # adopt
        read = s[s.index('static Job read(File f)'):s.index('static Job of(')]
        self.assertIn('ShaderLibs.noShaderStep(j.titleId())) j.codeOnly(true);', read, 'a job an older app made with the shader steps goes on with the code only')

    def test_no_shader_build_is_offered(self):
        od = (OD / 'Ondevice.java').read_text(encoding='utf-8')
        self.assertIn('shaders = lp != null && !ShaderLibs.noShaderStep(r.titleId);', od)
        setup = od.split('void askSetup(', 1)[1].split('void adopt(', 1)[0]
        self.assertIn('boolean none = ShaderLibs.noShaderStep(r.titleId);', setup)
        self.assertIn('Ui.Choices c = covered && !none ? new Ui.Choices(a)', setup)   # Full or Quick setup only where there is a shader set to choose
        self.assertIn('none ? Tx.s(R.string.setup_takes_few)', setup)   # code only also with DM_VK_LAYER=0: the time of the code alone
        self.assertIn('go.accept(c != null && c.picked() == 0)', setup)
        self.assertIn('adopt(f, pd, true, c.picked() == 0)', od)
        gs = (MAIN / 'GameSettings.java').read_text(encoding='utf-8')
        self.assertIn('boolean build = dump && !ShaderLibs.noShaderStep(g.titleId);', gs)
        self.assertIn('else if (build && w == 1) a.prepareShaders(g);', gs)
        self.assertIn('if (dump && !ShaderLibs.noShaderStep(g.titleId)) b.addView(Ui.action(a, 0, Tx.s(R.string.common_prepare_shaders)', gs)
        pack = (MAIN / 'Pack.java').read_text(encoding='utf-8')
        self.assertIn('return !ShaderLibs.noShaderStep(titleId) && libraryProblem(dir, titleId) != null', pack)   # the update card
        self.assertIn('return p != null && !p.noShaderStep && ShaderLibs.autoDelta(', pack)   # the automatic delta

    def test_the_shader_notes_offer_no_build(self):   # the first-start explanation and the note after a pack was added (test_android_shader_state.py runs the note)
        ma = (MAIN / 'MainActivity.java').read_text(encoding='utf-8')
        self.assertIn('PrepareText.LAYER_FIRST_RUN(!ShaderLibs.noShaderStep(g.titleId))', ma)
        self.assertIn('ShaderState.onDemandNote(Pack.isDump(game), !ShaderLibs.noShaderStep(id))', ma)
        self.assertIn('!ShaderLibs.noShaderStep(p.titleId))', (MAIN / 'Folders.java').read_text(encoding='utf-8'))
        self.assertIn('ShaderState.onDemandNote(Pack.isDump(new File(g.gameDir)), !ShaderLibs.noShaderStep(g.titleId))', (MAIN / 'PackUi.java').read_text(encoding='utf-8'))
        self.assertIn('if (!shaderStep) return s.trim();', (MAIN / 'PrepareText.java').read_text(encoding='utf-8'))


if __name__ == '__main__':
    unittest.main()
