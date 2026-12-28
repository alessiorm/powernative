"""The Prepare job's card is shown only in its sheet (Ondevice.sheet), never on Home: the source checks (no JVM, no phone)."""
import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
J = REPO / 'android/app/src'
ONDEVICE = (J / 'ondevice/java/dev/nxnative/android/Ondevice.java').read_text(encoding='utf-8')
MAIN = (J / 'main/java/dev/nxnative/android/MainActivity.java').read_text(encoding='utf-8')


class PrepareSheet(unittest.TestCase):
    def test_home_never_attaches_the_panel_view(self):
        m = re.search(r'static void attach\(MainActivity a\) \{(.*?)\n    \}', ONDEVICE, re.S)
        self.assertIsNotNone(m)
        self.assertNotIn('addView', m.group(1))
        self.assertNotIn('Ondevice.attach(this, content', MAIN)
        self.assertIn('Ondevice.attach(this);', MAIN)
        # the only place the card's view goes into a parent is the sheet's scroll view
        self.assertNotRegex(ONDEVICE, r'addView\((panel\.)?view[,)]')
        self.assertIn('View v = panel.view;', ONDEVICE)
        self.assertEqual(ONDEVICE.count('sv.addView(v);'), 1)

    def test_sheet_opens_for_a_needed_tap(self):
        self.assertIn('static String needsTap(Job j, boolean alive)', ONDEVICE)
        for kind in ('"failed"', '"goon"'):
            self.assertIn('return ' + kind, ONDEVICE)
        self.assertIn('autoSheet(needsTap(job, alive));', ONDEVICE)
        self.assertRegex(ONDEVICE, r'if \(news && resumed && !sheetShowing\(\)\) sheet\(a\);')
        # a job that only runs asks for nothing
        self.assertNotRegex(ONDEVICE, r'return "running"')

    def test_sheet_closes_when_the_job_goes(self):
        done = ONDEVICE.split('if (job == null || completed != null) {', 1)[1].split('return;', 1)[0]
        self.assertLess(done.index('view.setVisibility(View.GONE)'), done.index('closeSheet()'))
        self.assertLess(done.index('closeSheet()'), done.index('a.playPrepared('))

    def test_sheet_is_a_closable_bottom_sheet(self):
        self.assertIn('Tx.s(R.string.work_back)', ONDEVICE)
        self.assertIn('setCanceledOnTouchOutside(true)', ONDEVICE)
        self.assertIn('Gravity.BOTTOM', ONDEVICE)

    def test_buttons_stay_in_sight_under_the_scrolling_card(self):
        sheet = ONDEVICE.split('static void sheet(MainActivity a)', 1)[1].split('sheetDialog.show();', 1)[0]
        self.assertLess(sheet.index('sv.setFocusable(false)'), sheet.index('sv.addView(v)'))
        self.assertNotIn('.setTextIsSelectable(true)', ONDEVICE)
        self.assertIn('Ui.add(box, panel.actions, 12);', ONDEVICE)
        for b in ('buttons', 'goOn', 'anyway', 'skip', 'update'):
            self.assertRegex(ONDEVICE, r'Ui\.add\(actions, %s, \d+\);' % b)

    def test_setup_controls_stay_in_the_foreground(self):
        # Game settings replace the activity's content underneath a modal sheet.
        self.assertNotIn('manageGame(', ONDEVICE)
        self.assertNotIn('Ui.more(', ONDEVICE)
        self.assertNotIn('R.drawable.ic_more', ONDEVICE)
        self.assertIn('Tx.s(R.string.prepare_manage), Ui.Kind.QUIET, v -> manage()', ONDEVICE)
        self.assertIn('manageJob.setVisibility(running ? View.GONE : View.VISIBLE)', ONDEVICE)
        self.assertIn('Ui.add(card, manageJob,', ONDEVICE)
        self.assertIn('v -> optionsMenu(ti.game)', MAIN)

    def test_release_page_is_not_opened_behind_setup(self):
        self.assertRegex(ONDEVICE, r'closeSheet\(\);\s*Updater.checkNow\(a\);')
        updater = (J / 'main/java/dev/nxnative/android/Updater.java').read_text(encoding='utf-8')
        self.assertIn('a.offerRelease(got)', updater)
        self.assertRegex(MAIN, r'if \(!hasWindowFocus\(\)\) \{\s*pendingRelease = update;\s*return;')
        self.assertIn('if (pendingRelease != null) offerRelease(pendingRelease);', MAIN)
        self.assertRegex(MAIN, r'pendingRelease = null;\s*Updater.popup\(this, update\);')

    def test_a_started_prepare_opens_the_sheet_but_an_automatic_update_does_not(self):
        self.assertIn('Found f = new Found(card, play);', ONDEVICE)
        self.assertRegex(ONDEVICE, r'else if \(!f.card && resumed\) \{\s*String key = addedKey\(j\);\s*flow.follow\(key, f.play\);')
        self.assertIn('key.equals(addedKey(job))) sheet(a)', ONDEVICE)

    def test_play_follows_only_the_visible_prepare(self):
        self.assertIn('PrepareFlow.rewrite(f.build != null, f.code, again, shaders, card)', ONDEVICE)
        self.assertIn('flow.finish(addedKey(job)', ONDEVICE)
        self.assertIn('resumed && sheetShowing() && view.hasWindowFocus() && !gameRunning(a)', ONDEVICE)
        self.assertIn('if (d == sheetDialog) owner.flow.cancel()', ONDEVICE)
        self.assertIn('Ondevice.stopped(this)', MAIN)
        self.assertIn('a.playPrepared(completed, play.runSave)', ONDEVICE)
        self.assertIn('launchGame(game, runSave, true)', MAIN)

    def test_no_text_under_the_tall_tile(self):
        self.assertNotIn('portraitName', MAIN)

    def test_tile_opens_the_sheet(self):
        self.assertIn('Ondevice.sheet(this)', MAIN)


if __name__ == '__main__':
    unittest.main()
