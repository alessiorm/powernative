"""The launcher's Settings: a list of sections, the defaults of every game first (Picture, Speed, Controls, While playing), then the app's own pages. A setting that a game's
page has too is in the section of the same name, under the same title and in the same order, and resolves game value, else Settings', else the built-in one; Reset to defaults
clears every value a game has of its own. Source checks (the look and the pad focus are checked on the phone)."""
import re
import unittest
import sys as _sys
from pathlib import Path as _Path
_sys.path.insert(0, str(_Path(__file__).resolve().parent))   # the tests folder, for javatext (unittest by file name does not add it)
import javatext  # noqa: E402
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SRC = REPO / 'android/app/src/main/java/dev/nxnative/android'


def raw(name):
    with open(SRC / name, encoding='utf-8') as f: return f.read()   # with its R.string names, not javatext's English


def english():
    with open(REPO / 'android/app/src/main/res/values/strings.xml', encoding='utf-8') as f: return dict(re.findall(r'<string name="(\w+)"[^>]*>(.*?)</string>', f.read(), re.S))


def method(src, head):
    i = src.index(head)
    return src[i:src.index('\n    }\n', i)]


SECTIONS = {'picture': 'game_picture', 'speed': 'game_speed', 'controls': 'common_controls', 'playing': 'settings_group_playing', 'general': 'settings_group_general',
            'storage': 'settings_storage', 'updates': 'settings_group_updates', 'help': 'settings_group_help', 'advanced': 'settings_advanced'}


def page_rows(section):
    """A Settings page's rows, by their English titles, in order"""
    e = english()   # a row built in place, or by a class of its own (<Name>Setting.row)
    return [e[k or raw(f'{c}.java').split('String title = Tx.s(R.string.')[1].split(')')[0]] for k, c in
            re.findall(r'(?:choiceRow\("[^"]+", |new Ui\.Setting\(this, "[^"]+", Tx\.s\()R\.string\.(\w+)|(\w+Setting)\.row\(this', method(raw('MainActivity.java'), f'    private void {section}Page(SectionPage p) {{'))]


def game_rows(add, folded):
    """A game tab's rows: those always shown, and those folded under it (More, Advanced)"""
    g, e = raw('GameSettings.java'), english()
    title = r'(?:own\.\w+\()?(?:track\(recRows, Recommend\.\w+, )?(?:prepared\()?new Ui\.Setting\(a, "[^"]+", Tx\.s\(R\.string\.(\w+)\)'
    return [[e[k] for k in re.findall(head + title, g)] for head in (re.escape(add), re.escape(folded))]


class Grouping(unittest.TestCase):
    def test_sections(self):
        m = raw('MainActivity.java')
        enum = m[m.index('private enum Section {'):m.index('final String emoji;')]
        self.assertEqual(re.findall(r'R\.string\.(\w+)', enum), list(SECTIONS.values()))
        self.assertNotIn('settingsGroup', m, 'a section is named, never counted')
        self.assertNotRegex(m, r'label\.equals\(Tx\.s', 'and never told by its translated words')
        for s in SECTIONS: self.assertIn(f'{s}Page(pages.get(Section.{s.upper()}));', m)

    def test_every_setting_has_its_row(self):
        for section, rows in {
                'picture': ['Resolution', 'Upscaler', 'FSR sharpness', 'Screen fit', 'Performance overlay', 'Picture size', 'Shader counter', 'Screen rotation'],
                'speed': ['Frame rate cap', 'Frame generation', 'Dynamic resolution', 'GPU driver', 'Use fast cores'],
                'controls': ['On-screen controls', 'Touch controls style', 'Show / hide button', 'Button mapping', 'Button layout', 'Rumble', 'Motion sensitivity', 'Player 1',
                             'Open the in-game panel', 'In-game panel look'],
                'playing': ['Volume', 'Pause on return', 'Second screen', 'Time of day'],
                'storage': ['Folders', 'Console keys', 'Free up space', 'Keep the screen on during setup'],
                'help': ['Player wiki', 'Readiness check', 'Share log', 'Games in this app'],
                'advanced': ['Advanced switches', 'Tester settings', 'Show startup log', 'Graphics self-test', 'ADB control (debug)']}.items():
            self.assertEqual(page_rows(section), rows, section)
        for r in ('Theme', 'Background', 'Home layout', 'UI sounds', 'My sound'): self.assertIn(r, page_rows('general'))
        self.assertEqual(page_rows('updates')[0], 'Check for updates')

    def test_titles_fit(self):
        for s in SECTIONS:
            for r in page_rows(s): self.assertLessEqual(len(r), 31, r)

    def test_same_place_and_order_as_a_games_page(self):
        for section, add, folded in (('picture', 'picture.add(', 'rare.accept(PICTURE, '), ('speed', 'speed.add(', 'advanced.add('), ('controls', 'controls.add(', 'rare.accept(CONTROLS, ')):
            here = page_rows(section)
            for rows in game_rows(add, folded):
                both = [r for i, r in enumerate(rows) if r in here and r not in rows[:i]]
                self.assertTrue(both, section)
                self.assertEqual(both, [r for r in here if r in both], f'{section}: the same order in both')

    def test_wide_list_keeps_every_section_in_sight(self):   # a phone on its side: the captions give way, then the rows get tighter
        m = raw('MainActivity.java')
        b = method(m, '    private void buildSettings(')
        self.assertIn('SectionList left = new SectionList(this);', b)
        self.assertIn('left.caption(', b)
        self.assertIn('n.setMinHeight(dp(SectionList.TIGHT));', b)
        s = m[m.index('class SectionList extends ViewGroup'):]
        measure = s[s.index('protected void onMeasure('):s.index('protected void onLayout(')]
        self.assertNotRegex(measure, r'\.set(?!MeasuredDimension)\w+\(', 'nothing is set while measuring, or the page lays out for ever')
        self.assertLess(measure.index('measure(w, true, row)'), measure.index('measure(w, false, row)'))

    def test_advanced_page_lists_every_switch(self):
        a = raw('AdvancedPage.java')
        self.assertIn('if (query.isEmpty()) { groups(a, list, rows, titleId); return; }', a)
        self.assertNotIn('Switch(a)', a, 'no toggle that hides switches')

    def test_open_section_survives_a_new_theme(self):   # a new theme or language makes the activity again
        m = raw('MainActivity.java')
        self.assertIn('out.putString("settings_open", settingsOpen.name())', m)
        self.assertIn('settingsOpen = Section.valueOf(saved.getString("settings_open"))', m)


class Reset(unittest.TestCase):
    # what Reset to defaults leaves: the player's own work, facts a run noted, and what is a file or a save rather than a setting
    KEPT = {'pad_map': 'Button mapping', 'env': 'Extra environment', 'own_rate': 'a fact', 'render_wt': 'an old value was dropped once', 'save_migrated': 'a fact', 'ndsr_seen': 'a fact',
            'layer_pack': 'a note shown once', 'shader_update_dismissed': 'a card closed', 'cheats_on': 'which cheats, for when Cheats is on again', 'mods_off': 'which mods', 'lp_': "Link Play's host and room"}

    def test_clears_every_per_game_key(self):
        p = raw('Prefs.java')
        listed = set(re.findall(r'"(\w+)"', p.split('GAME_SETTINGS = {')[1].split('};')[0])) | set(re.findall(r'e\.remove\(gameKey\("(\w+)"', method(p, '    static void resetGame(')))
        stored = set()
        for f in ('Prefs.java', 'GameUpscaler.java', 'AppVolume.java', 'GpuDriver.java', 'GameLanguage.java', 'LinkPlay.java'):
            stored |= set(re.findall(r'gameKey\("(\w+)"', raw(f)))
        stored -= {'overlay_', 'opt_'}   # cleared key by key (OVERLAY_KEYS, the profile's options)
        self.assertGreater(len(stored), 40)
        self.assertEqual(stored - listed - set(self.KEPT), set(), 'a row of a game\'s page that Reset to defaults would leave changed')
        self.assertEqual(listed & set(self.KEPT), set())

    def test_clears_the_touch_controls(self):
        self.assertIn('TouchControls.gameDefault(c, titleId);', method(raw('Prefs.java'), '    static void resetGame('))
        t = raw('TouchControls.java')
        d = method(t, '    static void gameDefault(')
        self.assertIn('lookDefault(c, titleId);', d)
        for k in set(re.findall(r'gameKey\("(\w+)"', t)): self.assertIn(f'"{k}"', d)
        for k in ('MOUSE_POS', 'MOUSE_DRAG', 'MOUSE_WINDOW'): self.assertIn(k, d)

    def test_page_says_what_is_changed(self):
        g = raw('GameSettings.java')
        self.assertIn('Tx.s(R.string.game_reset_message, String.join(", ", changedNames))', g, 'the question names the settings')
        self.assertIn('reset[0].setVisibility(changedNames.isEmpty() ? View.GONE : View.VISIBLE)', g, 'no Reset with nothing to reset')
        # each row of a setting the game keeps is in the register: only a fixed row, and rows that open files or a page of their own, are not
        self.assertGreater(len(re.findall(r'\bown\.(?:add|keeps)\(', g)), 40)
        for head in ('picture.add(new Ui.Setting', 'rare.accept(PICTURE, new Ui.Setting', 'controls.add(new Ui.Setting', 'rare.accept(CONTROLS, new Ui.Setting'):
            for line in [x for x in g.splitlines() if head in x]: self.assertRegex(line, r'game_window\b|game_3d_scene\b', line.strip()[:120])


class PerGameInput(unittest.TestCase):
    def test_resolve_order(self):
        p = (SRC / 'Prefs.java').read_text(encoding='utf-8')
        self.assertIn('getBoolean(gameKey("rumble", titleId), rumble(c))', p)
        self.assertIn('getBoolean(gameKey("rotation_auto", titleId), rotationAuto(c))', p)
        self.assertIn('getInt(gameKey("panel_pad", titleId), panelPad(c))', p)
        self.assertIn('getBoolean("rotation_auto", false)', p)   # built-in
        tc = (SRC / 'TouchControls.java').read_text(encoding='utf-8')
        self.assertIn('getInt(Prefs.gameKey("mode", titleId), mode(c))', tc)
        self.assertIn('getInt("mode", MODE_AUTO)', tc)
        # a stored key of the main screen is untouched
        for key in ('"rumble"', '"rotation_auto"', '"panel_pad"', '"xbox_buttons"'): self.assertIn(key, p)

    def test_game_start_reads_game_value(self):
        a = (SRC / 'GameActivity.java').read_text(encoding='utf-8')
        for c in ('Prefs.panelPad(this, id)', 'TouchControls.mode(this, id)', 'Prefs.rotationAuto(a, titleId)', 'Prefs.rumble(', 'Prefs.xboxButtons(this, id)', 'Prefs.padMap(this, id)'):
            if c.startswith('Prefs.rumble'): continue
            self.assertIn(c, a)

    def test_game_page_rows(self):
        g = (SRC / 'GameSettings.java').read_text(encoding='utf-8')
        for title in ('Rumble', 'On-screen controls'):
            self.assertRegex(g, r'controls\.add\(own\.add\(new Ui\.Setting\(a, "[^"]+", "%s"' % re.escape(title))
        for title in ('Button layout', 'Open the in-game panel'):   # rarely changed: folded under More
            self.assertRegex(g, r'rare\.accept\(CONTROLS, own\.add\(new Ui\.Setting\(a, "[^"]+", "%s"' % re.escape(title))
        self.assertRegex(g, r'rare\.accept\(PICTURE, own\.add\(new Ui\.Setting\(a, "[^"]+", "Screen rotation"')
        self.assertIn('Default (Settings: %1$s)', g)   # the list's first choice; the row shows the value alone, and a tag when it is changed
        self.assertNotIn('ownLabel(', g)


def setUpModule():
    javatext.install()   # the launcher text is in strings.xml: this module reads the Java source with its English


def tearDownModule():
    javatext.uninstall()


if __name__ == '__main__':
    unittest.main()
