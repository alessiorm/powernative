"""The launcher's game page (android/app GameSettings.java with MainActivity.gameTab, Ui.java: ⋯ on a card opens it; tabs Performance, Saves, Storage): every per-game setting still has its row and its
picker or switch, rows keep their titles short enough for one line on a phone, and the page's parts (Recommended / Custom, the sections, the wide window's rail)
are there. Source checks only: the look is checked on the phone (android/README.md, The launcher)."""
import re
import unittest
import sys as _sys
from pathlib import Path as _Path
_sys.path.insert(0, str(_Path(__file__).resolve().parent))   # the tests folder, for javatext (unittest by file name does not add it)
import javatext  # noqa: E402
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SRC = REPO / 'android/app/src/main/java/dev/nxnative/android'

# A row's title, one line at the normal font scale on a 1080-wide phone (about 22 characters with a switch at its end)
MAX_TITLE = 22


def titles(src):
    return re.findall(r'new Ui\.Setting\((?:a|this), "[^"]+", "([^"]+)"', src)


class GameSettingsPage(unittest.TestCase):
    def test_gpu_report(self):
        prefs = (SRC / 'Prefs.java').read_text()
        self.assertIn('"gpu_report"', prefs.split('GAME_SETTINGS')[1].split(';')[0])
        self.assertIn('getBoolean(gameKey("gpu_report", id), false)', prefs)
        self.assertIn('Prefs.gpuReport(a, id, on)', self.gs)
        activity = (SRC / 'GameActivity.java').read_text()
        block = activity.split('if (Prefs.gpuReport(this, id)) {')[1].split('}')[0]
        for setting in ('QS_TRACE=2048', 'GPUPROF=300', 'MEMLOG=128', 'TEX_PEEK=all', 'TEX_PEEK_LINES=128'):
            self.assertIn('DM_VK_' + setting, block)

    def setUp(self):
        self.gs = (SRC / 'GameSettings.java').read_text(encoding='utf-8')

    def test_every_setting_reachable(self):
        for call in ('presets(a, g, again)', 'resolution(a, g, again)', 'scene(a, g, again)', 'upscaler(a, g, again)', 'sharpness(a, g, again)', 'dlssMode(a, g, again)',
                     'clarity(a, g, again)', 'dlssSharp(a, g, again)', 'display(a, g, again)', 'aspect(a, g, again)', 'cap(a, g, again)', 'drs(a, g, again)',
                     'driver(a, g, again)', 'gpuTiming(a, g, again)', 'language(a, g, again)', 'xbox(a, g, again)', 'PadMapUi.forGame(a, g, again)', 'env(a, g, again)',
                     'Prefs.resetGame(a, id)', 'Prefs.backToRecommended(a, id)'):
            self.assertIn(call, self.gs, f'{call}: its row is gone')
        for setter in ('fullVegetation', 'skipLayers', 'hold60', 'decouple', 'instancedDraws', 'classicPasses', 'keepGpuUp', 'psoAsync', 'pinThreads'):
            self.assertIn(f'Prefs.{setter}(a, id, on)', self.gs, f'{setter}: its switch is gone')
        self.assertIn('Prefs.ramSaverLevel(a, id, w)', self.gs, 'RAM saver: one row, Off / On / Strong')
        self.assertIn('Prefs.rumbleOwn(a, id, ', self.gs)
        self.assertIn('Prefs.pauseOnReturnOwn(a, id, ', self.gs)   # Settings' default first, then the game's own
        self.assertIn('Prefs.gameOption(a, id, opt.env, checked)', self.gs, "the profile's options")

    def test_keep_gpu_clock_up(self):   # PR 472's ADPF rule as a player switch: off by default (heat) unless the profile recommends it, on passes DM_VK_ADPF_SPAN_ANY=1, in Speed, cleared by Reset to defaults
        prefs = (SRC / 'Prefs.java').read_text(encoding='utf-8')
        self.assertIn('static boolean keepGpuUp(Context c, String titleId) { return of(c).getBoolean(gameKey("vk_adpf_span_any", titleId), Recommend.bool(rec(c, titleId, Recommend.KEEP_GPU), false)); }', prefs, 'off by default, unless recommended')
        self.assertRegex(prefs, r'GAME_SETTINGS = \{[^}]*"vk_adpf_span_any"', 'Reset to defaults clears it')
        act = (SRC / 'GameActivity.java').read_text(encoding='utf-8')
        self.assertIn('if (Prefs.keepGpuUp(this, id)) env.add("DM_VK_ADPF_SPAN_ANY=1");', act, 'only the switch on passes the env line')
        self.assertNotIn('DM_VK_ADPF_SPAN=', act, 'the launcher never sets the share itself')
        self.assertRegex(self.gs, r'advanced\.add\(own\.add\(track\(recRows, Recommend\.KEEP_GPU, new Ui\.Setting\(a, "[^"]+", "Keep GPU clock up", null\)\.toggle\(a, Prefs\.keepGpuUp\(a, id\)', 'a row under Advanced on the Speed tab, with its Recommended tag')
        self.assertIn('the phone runs warmer', self.gs, 'the row says the cost')

    def test_short_titles(self):
        t = titles(self.gs)
        self.assertGreater(len(t), 25)
        for s in t: self.assertLessEqual(len(s), MAX_TITLE, f'"{s}" does not fit on one line')
        self.assertIn('Hidden layers off', t)
        self.assertIn('hid.badge("Experimental")', self.gs, 'the speedhack says it is experimental')

    def test_sections(self):
        for key, label in (('picture', 'Picture'), ('speed', 'Speed'), ('options', 'Game options'), ('controls', 'Controls'), ('advanced', 'Advanced')):
            self.assertIn(f'"{key}", ', self.gs); self.assertIn(f'"{label}")', self.gs)
        self.assertIn('new Ui.Segmented(a, new String[] {"Recommended", "Custom"}', self.gs)
        self.assertIn('screenWidthDp >= 600', self.gs, 'a wide window gets the left column')
        self.assertIn('Ui.navItem(a, e, labels[k]', self.gs, 'the left column lists the tabs'); self.assertIn('column(a, content, all, reset[0])', self.gs)
        self.assertNotIn('Ui.sheet(a, "Game settings', self.gs, 'a page, not a dialog')

    def test_ui_helpers(self):
        ui = (SRC / 'Ui.java').read_text(encoding='utf-8')
        for h in ('static final class Segmented', 'static TextView navItem(', 'static TextView statusChip(', 'Setting says(CharSequence on, CharSequence off)', 'static LinearLayout tabs(',
                  'Setting badge(CharSequence s)', 'Setting sub()'):
            self.assertIn(h, ui)

    def test_one_page(self):   # Options opens the game's page: the settings, Saves, Files and setup under tabs, Play in its header
        ma = (SRC / 'MainActivity.java').read_text(encoding='utf-8')
        self.assertIn('private void manage(Game g) { GameSettings.open(this, g); }', ma, 'no floating menu')
        self.assertNotIn('Ui.sheet(this, null, box)', ma)
        self.assertIn('new String[] {PICTURE, SPEED, CONTROLS, GAME, SAVES, STORAGE}', self.gs)
        for label in ('game_picture', 'game_speed', 'common_controls', 'game_game', 'game_saves', 'game_storage'): self.assertIn(label, self.gs.split('private static String tabLabel(')[1].split('}')[0])
        self.assertIn('Ui.tabs(a, labels, t, ', self.gs)
        bar = self.gs.split('private static void topBar(')[1].split('\n    }\n')[0]
        self.assertIn('v -> a.launch(g)', bar, 'Play in the top bar (a round button on a narrow window, the left column has it on a wide one)')
        self.assertIn('name.setMaxLines(play ? 2 : 1)', bar, 'a long name wraps on a narrow window')
        m = ma.split('void gameTab(LinearLayout content, Game g, boolean savesTab) {')[1].split('\n    }\n')[0]
        for s in titles(m): self.assertLessEqual(len(s), MAX_TITLE, s)
        for call in ('SaveUi.backup(this, g)', 'SaveUi.restoreList(this, g)', 'SaveUi.importPick(this, g)', 'Ondevice.prepare(this, new File(g.gameDir), true)',
                     'Ondevice.manageJob(this)', 'PackUi.exportPick(this, g)', 'PackUi.importPick(this, g)', 'Folders.dialog(this, g)', 'Shortcuts.pin(this, g)', 'shareLog(g.titleId)', 'confirmRemove(g)'):
            self.assertIn(call, m, f'{call}: the page lost it')
        self.assertIn('void gameSettings(Game g)', ma)
        self.assertIn('out.putString("game_settings", settingsGame.gameDir)', ma, 'a fold or unfold keeps the page')

    def test_switch_lines_follow_the_switch(self):   # a switch's second line says what its state does, never the opposite state
        self.assertIn('says(); });   // the value line follows the switch', (SRC / 'Ui.java').read_text(encoding='utf-8'))
        for name in ('hold', 'full', 'vegetation', 'hid'): self.assertRegex(self.gs, name + r'(\.badge\("Experimental"\))?\.says\(', name)
        self.assertNotIn('Off: drops to 30', self.gs)
        self.assertNotIn('Long-press', self.gs, 'no row has a long press')
        self.assertNotIn('.help(', self.gs)

    def test_rows_say_what_they_do(self):   # seen on the folded 1080 px screen: tags squeezing the text, "Needs Prepare again (Pr…" in place of the description
        ui = (SRC / 'Ui.java').read_text(encoding='utf-8')
        row = ui.split('static final class Setting {')[1].split('private void line()')[0]
        self.assertIn('value.setMaxLines(8);', row, 'a description wraps instead of being cut')
        self.assertLess(row.index('col.addView(value'), row.index('col.addView(tags'), 'the tags on their own line, under the text')
        self.assertIn('Setting status(CharSequence s)', ui)
        self.assertIn('s.value(opt.description);', self.gs, "an option's row always says what it does")
        self.assertIn('Needs an update of the game (Files and setup › Update)', self.gs, 'and what to do for it')
        self.assertIn('optionIcon(opt.env)', self.gs)
        for env, icon in (('DM_OOT_MAX_RESOLUTION', '🔭'), ('DM_OOT_TEXTURE_POOL_X2', '🧠'), ('DM_OOT_FPS_UNLOCK', '⏩')): self.assertIn(icon, self.gs, env)
        self.assertNotIn('"Default · "', (SRC / 'PadMapUi.java').read_text(encoding='utf-8'), 'Button mapping never reads Default · Default')

    def test_option_descriptions_for_players(self):   # game.tsv option rows: plain sentences for the player, no developer wording
        rows = [l.split('\t') for p in sorted((REPO / 'dm/games').glob('*/game.tsv')) for l in p.read_text(encoding='utf-8').splitlines() if l.startswith('option\t')]
        self.assertGreater(len(rows), 2)
        for r in rows:
            d = r[3]
            self.assertGreater(len(d), 40, r[2]); self.assertLess(len(d), 260, r[2])
            for word in ('guest memory', 'allocation', 'update step', 'capped at', ';', '|'): self.assertNotIn(word, d, f'{r[2]}: {word}')

if __name__ == '__main__':
    unittest.main()


def setUpModule():
    javatext.install()   # the launcher text is in strings.xml: this module reads the Java source with its English


def tearDownModule():
    javatext.uninstall()


if __name__ == '__main__':
    unittest.main()
