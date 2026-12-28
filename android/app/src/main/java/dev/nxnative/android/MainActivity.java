package dev.nxnative.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.Intent;
import android.content.res.Configuration;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.ProgressBar;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * The launcher. Two pages in one activity (so every picker's result comes back here): Home, the short path to playing (pick your dump, prepare it, Play), and Settings
 * (the defaults of every game, GPU driver, folders, the Readiness check, the self-test, logs, the build), opened with the gear in Home's header; Back returns to Home.
 * <p>
 * Home: the All files access card while it is missing, a game being prepared (Ondevice: shown while there is a job), then the games, each a square tile (TileGrid) with its letter or icon, name,
 * state chip and warning badge, no button: a tap opens the game's page (GameSettings: its settings, saves, folders, Prepare again, removal; Play in its header);
 * a state that needs an action (Prepare, Pick it again) is done by tapping its chip. A controller works as in the in-game panel (PadFocus). With no game, a single card says what to do and has Add game. "Add game" takes a dump folder or .nup of any game this APK has a profile for
 * (Profile: one host per game), or a folder that holds several (all added, one summary: addAll): the best pack PackFind finds (the picked pack folder, the app's,
 * beside the game, &lt;id&gt;-work/&lt;any&gt; up to three folders above it) is used when it fits or only needs the automatic shader update, else the app offers to
 * prepare one on the phone (or a card with Prepare, from a folder of games). A game without a profile in this APK is refused with a sentence (Profile.missing),
 * never started.
 * <p>
 * Each page sits in one ScrollView over the drifting bananas, so it scrolls on any screen (the folded phone's outer display, landscape, a split window), at a
 * readable width, centered on a wide window. The activity handles rotation itself (configChanges), so a size change builds the page again (onConfigurationChanged).
 */
public final class MainActivity extends Activity {
    private static final int PICK_GAME = 1, PICK_PACK = 2, PICK_DLL = 3, PICK_DRIVER = 4, PICK_NUP = 5, PICK_NUP_HERE = 6, PICK_BG = 7, PICK_SND = 8, PICK_GAMES_FOLDER = 12, PICK_NSP = 60, PICK_PROD_KEYS = 61, PICK_TITLE_KEYS = 62;   // (9 is UsersUi.PICK_PHOTO; not 50: GameCopy.PICK_TREE)
    static final int REQ_DRIVER = PICK_DRIVER;
    private static final int SAVE_PIPELINES = 4321;
    private String pipelineGame;
    private boolean exportingPipelines;

    private final List<Game> games = new ArrayList<>();
    private LinearLayout gameBox;   // the game cards (refresh)
    private View accessCard;
    private BananaBackgroundView bananas;   // the drifting bananas behind the screen
    private TextView poppedText;   // Settings › About: "Bananas Popped: n" (null when Settings is not shown)
    private Ui.Setting overlayRow, resRow, capRow, sharpRow, drsRow, lsfgRow, gpuRow, updateRow, updatesLine, keysRow, timeRow, channelRow, lookRow, panelRow, oneRow;
    /** The update dot on the dock's Settings button (Updater.dot) */
    private View updateDot; private View settingsButton;
    private boolean resumed, settingsPage;
    private boolean usersPage;   // the Users page (UsersUi) in place of Home
    private String usersEdit;   // the player whose own page it shows, else the page of all players
    private boolean advancedOpen;   // the Advanced page (AdvancedPage) is open over Settings or a game's page
    private String advancedTitleId, advancedName;   // its game (null: Settings' page for every game)
    private Game settingsGame;   // the game whose settings page shows (GameSettings), else null
    private boolean merged;   // the list's duplicates were merged (Game.collapse) since this activity started
    private File pendingGame;   // a game folder (or .nup) waiting for its pack folder
    private String pendingId;
    private File pendingPackPick;   // the pack folder the user just picked (remembered in Prefs once it is accepted)

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (saved != null) pipelineGame = saved.getString("pipeline_game");
        if (saved != null) settingsPage = saved.getBoolean("settings");
        if (saved != null && saved.getString("settings_open") != null) settingsOpen = Section.valueOf(saved.getString("settings_open"));
        if (saved != null && saved.getString("game_settings") != null)   // a fold or unfold makes the activity again: the game's settings page stays open
            for (Game g : Game.load(this)) if (g.gameDir.equals(saved.getString("game_settings"))) { settingsGame = g; break; }
        FrameLayout frame = new FrameLayout(this);
        bananas = new BananaBackgroundView(this);
        frame.addView(bananas, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        bananas.setOnPop(() -> {   // a popped banana: counted, a light tick, and Settings' counter if it shows
            long n = Prefs.addBananaPopped(this);
            bananas.performHapticFeedback(android.view.HapticFeedbackConstants.CLOCK_TICK);
            if (poppedText != null) poppedText.setText(poppedLine(n));
        });
        bananas.setLook(Prefs.background(this));
        setContentView(frame);
        frame.getViewTreeObserver().addOnGlobalFocusChangeListener((o, n) -> {
            if (n == null) return;
            if (!n.isInTouchMode()) UiSound.tick(this);   // a controller or keyboard moves the focus
            if (n.getTag() instanceof TileInfo) selectTile(n);   // the focused tile grows and the dock says what it is
            hintUpdate();
        });   // a controller or keyboard moves the focus
        PadFocus.watch(getWindow());   // a controller: the focus frame (PadFocus)
        build();
        if (saved == null && !ProgramSwitch.take(this, getIntent())) { setIntent(gated(getIntent())); fromIntent(getIntent()); GameReturn.back(this, getIntent()); }   // ProgramSwitch: a game of several programs starts its next program   // start() reads no_pause from getIntent() too; GameReturn: Home made anew by the app's icon while a game runs
        GpuGl.probe(this, () -> { if (!isFinishing() && settingsGame != null) gameSettingsAgain(); });   // the GPU's name and, before any readiness check, the system driver's facts for the recommendations
        Updater.changed = this::updatesChanged;
        Updater.onStart(this);   // the release app: a newer release on GitHub opens the update popup (once per process start: not on a resume or a rotation)
        // the games folders (GamesFolders): looked through once per process start, never on a resume or a rotation; new games get cards (GamesFolder.Trigger)
        if (GamesFolder.startDue() && !GamesFolders.folders(this).isEmpty()) lookForGames(GamesFolder.Trigger.START, null);
    }

    @Override protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        out.putString("pipeline_game", pipelineGame);
        out.putBoolean("settings", settingsPage);
        if (settingsPage && settingsOpen != null) out.putString("settings_open", settingsOpen.name());   // a new theme or language makes the activity again: the same section
        if (settingsGame != null) out.putString("game_settings", settingsGame.gameDir);
    }

    /** Rotation, a window resize: the same page again */
    @Override public void onConfigurationChanged(Configuration c) {
        super.onConfigurationChanged(c);
        int y = settingsGame != null ? scrollY() : 0;
        homeStale = true;   // a kept Home was laid out for the old window
        build();
        if (settingsGame != null) scrollTo(y);
        if (resumed) { onResumeViews(); if (onHome()) Ondevice.resume(this); }
    }

    /** Home shows (not Settings, not a game's settings page) */
    private boolean onHome() { return !settingsPage && !usersPage && settingsGame == null; }
    boolean isOnSubpage() { return !onHome(); }
    void openSettingsPage() { page(true); }
    List<Game> homeGames() { return games; }
    View makeAccessCard() { return accessCard(); }
    void setAccessCardView(View v) { accessCard = v; }
    void checkCard(Game card, TextView st, Ui.Action play, LinearLayout info) { check(card, st, play, info, new TileInfo(card.name, st, v -> launch(card))); }   // Switch2Home

    /** Home ↔ Settings */
    /** The Advanced page in place of the current one (AdvancedPage); Back returns to it */
    void openAdvanced(String titleId, String name) {
        advancedOpen = true;
        advancedTitleId = titleId;
        advancedName = name;
        placePush();
        build();
    }

    private void closeAdvanced() {
        advancedOpen = false;
        build();
        placePop();
        if (resumed) onResumeViews();
    }

    /** The Users page: the players as round pictures (UsersUi); Back returns to Home */
    void openUsersPage() { openUsers(); }   // Switch2Home's avatar and Users circle
    private void openUsers() {
        advancedOpen = false;
        settingsPage = false;
        settingsGame = null;
        usersPage = true;
        usersEdit = null;
        places.clear();
        Ondevice.pause(this);
        build();
        if (resumed) onResumeViews();
    }

    /** UsersUi: a player's own page, back to all players, a changed player (the dock's picture), the page built again */
    void usersEdit(String uid) { if (usersEdit == null) placePush(); usersEdit = uid; build(); }
    void usersBack() { usersEdit = null; build(); placePop(); }
    void userChanged() { styleUserButton(); }
    void rebuildUsers() { buildAgain(); }

    void page(boolean settings) {
        advancedOpen = false;
        settingsOpen = null;
        places.clear();
        boolean wasUsers = usersPage;
        usersPage = false;
        usersEdit = null;
        if (!wasUsers && settingsPage == settings && settingsGame == null) return;
        settingsPage = settings;
        settingsGame = null;
        if (settings) Ondevice.pause(this);   // the job's tile is on Home only: no updates while Settings shows
        build();
        if (resumed) { onResumeViews(); if (!settings) Ondevice.resume(this); }
    }

    /** A game's settings page (a tap on its tile, GameSettings): a full page in place of Home; Back returns to Home */
    void gameSettings(Game g) {
        advancedOpen = false;
        places.clear();
        settingsGame = g;
        settingsPage = false;
        Ondevice.pause(this);
        build();
        if (resumed) onResumeViews();
    }

    /** The game's settings page again after a choice changed its rows, scrolled where it was */
    private void gameSettingsAgain() { if (settingsGame != null) buildAgain(); }

    private View pageRoot() { return bananas.getParent() instanceof View ? (View) bananas.getParent() : bananas; }

    /** A controller: B goes back one level (a game's page or Settings to Home), L1 / R1 switch a game page's tabs; the rest is Android's focus (D-pad, A) */
    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        PadFocus.used(e);
        int k = e.getKeyCode();
        if (PadFocus.isBack(k) && (settingsPage || usersPage || settingsGame != null || advancedOpen)) {
            if (e.getAction() == KeyEvent.ACTION_UP && !paneLeave()) onBackPressed();
            return true;
        }
        if (PadFocus.isBack(k) && onHome() && moveId == null && selectedTile != null && within(getCurrentFocus(), about)) {   // from Play, Update, Options to their game
            if (e.getAction() == KeyEvent.ACTION_UP) selectedTile.requestFocus();
            return true;
        }
        if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0 && (k == KeyEvent.KEYCODE_BUTTON_A || k == KeyEvent.KEYCODE_DPAD_CENTER || k == KeyEvent.KEYCODE_ENTER)) UiSound.select(this);
        if (moveId != null && onHome() && moveKey(e)) return true;
        if (!advancedOpen && Switch2Home.onKey(this, e)) return true;   // ours: that Home has its own shortcuts
        if (k == KeyEvent.KEYCODE_BUTTON_X && onHome() && !advancedOpen) {   // Hold X: the focused game's options, as a long press
            View f = getCurrentFocus();
            if (f != null && f.getTag() instanceof TileInfo && !((TileInfo) f.getTag()).work) {
                if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 1) f.performLongClick();
                return true;
            }
        }
        if (k == KeyEvent.KEYCODE_BUTTON_Y && onHome() && !advancedOpen) {   // Home: the selected game's page (Options)
            TileInfo ti = getCurrentFocus() != null && getCurrentFocus().getTag() instanceof TileInfo ? (TileInfo) getCurrentFocus().getTag() : selected();
            if (ti != null && ti.game != null) {
                if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0) manage(ti.game);
                return true;
            }
        }
        int step = PadFocus.tabStep(k);
        if (step != 0 && settingsGame != null) {
            if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0 && GameSettings.stepTab(settingsGame, step)) { paneNext = within(getCurrentFocus(), splitScroll); gameSettingsTop(); }
            return true;
        }
        return super.dispatchKeyEvent(e);
    }

    private float tapX, tapY;
    private long tapAt;

    /** The select sound (UiSound) for a tap that lands on something with a click action: a touch that goes nowhere, or a scroll, is silent */
    @Override public boolean dispatchTouchEvent(android.view.MotionEvent e) {
        PadFocus.used(e);
        int a = e.getActionMasked();
        if (a == android.view.MotionEvent.ACTION_DOWN) { tapX = e.getRawX(); tapY = e.getRawY(); tapAt = e.getEventTime(); }
        else if (a == android.view.MotionEvent.ACTION_UP) {
            float slop = android.view.ViewConfiguration.get(this).getScaledTouchSlop();
            boolean tap = Math.abs(e.getRawX() - tapX) <= slop && Math.abs(e.getRawY() - tapY) <= slop && e.getEventTime() - tapAt < android.view.ViewConfiguration.getLongPressTimeout();
            if (tap && clickableAt(getWindow().getDecorView(), e.getRawX(), e.getRawY())) UiSound.select(this);
        }
        return super.dispatchTouchEvent(e);
    }

    private static boolean clickableAt(View v, float x, float y) {
        int[] at = new int[2];
        v.getLocationOnScreen(at);
        if (v.getVisibility() != View.VISIBLE || x < at[0] || y < at[1] || x >= at[0] + v.getWidth() || y >= at[1] + v.getHeight()) return false;
        if (v instanceof ViewGroup) {
            ViewGroup g = (ViewGroup) v;
            for (int i = g.getChildCount() - 1; i >= 0; i--) if (clickableAt(g.getChildAt(i), x, y)) return true;
        }
        return v.hasOnClickListeners() && v.isEnabled();   // a view that is only "clickable" (a card with no action) is silent
    }

    // ---- A controller through the levels of a page: A goes one level in, B one level out, back to the row it came from. On a split page (a game's, Settings) the levels are the list
    // at the left and the rows at the right; Advanced, a player's page and a narrow window's Settings section are pages of their own over the one they were opened from ----
    private boolean paneNext;   // the page being built opens with the focus in its right pane
    private final java.util.ArrayDeque<int[]> places = new java.util.ArrayDeque<>();   // where each page under the current one was: {scroll, index of the focused view or -1}

    private static boolean within(View v, View parent) {
        if (v == null || parent == null) return false;
        for (Object p = v; p instanceof View; p = ((View) p).getParent()) if (p == parent) return true;
        return false;
    }

    /** An item of a split page's left list was picked: with a controller the focus goes on into its rows. True: that is all, its rows show already */
    boolean paneEnter(View item, boolean shown) {
        paneNext = !item.isInTouchMode();
        if (!shown || !paneNext) return false;
        paneNext = false;
        paneFocus();
        return true;
    }

    private void paneFocus() {
        View v = splitScroll == null ? null : PadFocus.first(PadFocus.focusables(splitScroll));
        if (v != null) v.requestFocus();
    }

    /** B in the right pane: the focus back on the left list's selected item; false when it is not in the pane (then the page closes) */
    private boolean paneLeave() {
        View f = getCurrentFocus();
        if (f == null || f.isInTouchMode() || !within(f, splitScroll)) return false;
        for (View v : PadFocus.focusables(pageRoot())) if (v.isSelected() && !within(v, splitScroll)) return v.requestFocus();
        return false;
    }

    private void placePush() {
        View f = getCurrentFocus();
        places.push(new int[] {scrollY(), f == null || f.isInTouchMode() ? -1 : PadFocus.focusables(pageRoot()).indexOf(f)});
    }

    /** The page built again is put where it was: its scroll, and a controller's focus on the same row */
    private void placePop() {
        int[] p = places.poll();
        if (p == null) return;
        scrollTo(p[0]);
        if (p[1] >= 0) pageRoot().post(() -> {
            java.util.ArrayList<View> l = PadFocus.focusables(pageRoot());
            if (!l.isEmpty() && !pageRoot().isInTouchMode()) l.get(Math.min(p[1], l.size() - 1)).requestFocus();
        });
    }

    /** The current page again after a choice changed it, where it was */
    private void buildAgain() { placePush(); build(); placePop(); }

    /** The game's page at its top (another tab) */
    void gameSettingsTop() { if (settingsGame != null) build(); }

    /** The page's ScrollView (Ui.page: the first view above the bananas) */
    private android.widget.ScrollView pageScroll() {
        FrameLayout frame = (FrameLayout) bananas.getParent();
        return frame.getChildCount() > 1 && frame.getChildAt(1) instanceof android.widget.ScrollView ? (android.widget.ScrollView) frame.getChildAt(1) : null;
    }
    private android.widget.ScrollView splitScroll;   // the right pane of a split page (newPane), else null
    private int scrollY() { android.widget.ScrollView s = splitScroll != null ? splitScroll : pageScroll(); return s == null ? 0 : s.getScrollY(); }
    private void scrollTo(int y) { android.widget.ScrollView s = splitScroll != null ? splitScroll : pageScroll(); if (s != null && y > 0) s.post(() -> s.scrollTo(0, y)); }

    /** The right pane of a split page: a column in its own scroll view beside the left column in body; returns the column */
    LinearLayout newPane(LinearLayout body) {
        android.widget.ScrollView sv = new android.widget.ScrollView(this);
        sv.setClipToPadding(false);
        sv.setVerticalScrollBarEnabled(false);
        sv.setOverScrollMode(View.OVER_SCROLL_NEVER);
        LinearLayout pane = new LinearLayout(this);
        pane.setOrientation(LinearLayout.VERTICAL);
        pane.setPadding(0, dp(4), dp(4), dp(16));
        sv.addView(pane, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f);
        lp.setMarginStart(dp(16));
        if (HintBar.hasPad(this)) lp.bottomMargin = dp(40);   // the hint bar's own room: it never covers a row
        body.addView(sv, lp);
        splitScroll = sv;
        return pane;
    }

    private Section settingsOpen;   // a narrow window: the section of Settings that is open, null for the list of sections
    private static Section settingsShown = Section.PICTURE;   // the section the wide page shows

    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() {
        if (ReleasePage.back(this)) return;   // the release page over Home
        if (Switch2GameSheet.close(this)) return;   // the Switch 2 Home's game sheet
        if (moveId != null) { endMove(false); return; }   // a lifted game goes back to its place
        if (advancedOpen) closeAdvanced();
        else if (usersPage) { if (usersEdit != null) usersBack(); else page(false); }
        else if (settingsPage && settingsGame == null && settingsOpen != null && getResources().getConfiguration().screenWidthDp < 600) { settingsOpen = null; build(); placePop(); }   // a section back to the list
        else if (settingsPage || settingsGame != null) page(false);
        else super.onBackPressed();
    }

    // ---- Home behind a page: its views are kept while Settings, a game's page or the Users page shows, and Back puts them in again as they were (the row's place, the selected
    // game, each card's checked state). It is built again only when something it shows changed meanwhile (homeSignature), and then the same game stays selected ----
    private boolean homeShown;   // the frame holds Home's views
    private boolean homeStale;   // refresh() was asked for while Home was away
    private Kept homeKept;

    private static final class Kept {
        final List<View> views = new ArrayList<>();
        LinearLayout gameBox;
        View accessCard, focus;
        HintBar hint;
        String signature, selected;
        File pack;   // the opened game's pack.tsv: its page can change the pack without a word to Home
        long packTime;
    }

    private void homeKeep(FrameLayout frame) {
        Kept k = new Kept();
        for (int i = 1; i < frame.getChildCount(); i++) k.views.add(frame.getChildAt(i));
        k.gameBox = gameBox;
        k.accessCard = accessCard;
        k.hint = hint;
        View f = getCurrentFocus();
        k.focus = f != null && f != frame && PadFocus.focusables(frame).contains(f) ? f : null;
        k.signature = homeSignature();
        k.selected = selectedTile != null && selectedTile.getTag() instanceof TileInfo && ((TileInfo) selectedTile.getTag()).game != null ? ((TileInfo) selectedTile.getTag()).game.orderId() : null;
        if (settingsGame != null) { k.pack = new File(settingsGame.packDir, "pack.tsv"); k.packTime = k.pack.lastModified(); }
        homeStale = moveId != null;   // a lifted game goes back to its place: a new row
        homeKept = k;
    }

    /** Puts the kept Home in again; false when there is none or it must be built again */
    private boolean homeBack(FrameLayout frame) {
        Kept k = homeKept;
        homeKept = null;
        if (k == null) return false;
        if (k.pack != null && k.pack.lastModified() != k.packTime) {
            for (Game g : games) if (k.pack.equals(new File(g.packDir, "pack.tsv"))) invalidateGame(g.titleId);
            homeStale = true;
        }
        if (homeStale || k.gameBox == null || !k.signature.equals(homeSignature())) { keepSelected = k.selected; return false; }
        splitScroll = null;
        poppedText = null;
        overlayRow = null;
        gameBox = k.gameBox;
        accessCard = k.accessCard;
        hint = k.hint;
        for (View v : k.views) frame.addView(v);
        homeShown = true;
        hintUpdate();
        View f = k.focus != null ? k.focus : selectedTile;
        if (f != null) frame.post(() -> { if (homeShown && f.isAttachedToWindow() && !f.isInTouchMode()) f.requestFocus(); });
        return true;
    }

    /** What Home shows, as far as the stored settings say it: the games, their order and names, the layout, the players, the shader check. Not the settings a game reads when it runs */
    private String homeSignature() { return Prefs.homeState(this) + "\n" + Ondevice.sampleSignature() + "\n" + Ondevice.showing(); }

    /** (Re)builds the current page above the bananas (Ui.page: the same gutter, width and header spacing as every screen; a game's settings page wider on a wide window, for its rail) */
    private void build() {
        FrameLayout frame = (FrameLayout) bananas.getParent();
        if (homeShown && !onHome()) homeKeep(frame);   // a page opens over Home: its views wait for Back
        homeShown = false;
        while (frame.getChildCount() > 1) frame.removeViewAt(1);
        if (!onHome() && moveId != null) { Prefs.gameOrderOwn(this, moveOrig); Prefs.homeSort(this, moveSort); moveId = null; moveOrig = null; }   // a lifted game is put back when Home is left
        boolean s2Home = onHome() && !advancedOpen && Prefs.switch2Ui(this);   // ours: the Switch 2 Home instead (Settings › App)
        bananas.setVisibility(s2Home ? View.GONE : View.VISIBLE);
        if (s2Home) { homeKept = null; accessCard = null; gameBox = null; overlayRow = null; Switch2Home.build(this, frame); refresh(); return; }
        if (onHome() && !advancedOpen && homeBack(frame)) return;
        boolean wide = getResources().getConfiguration().screenWidthDp >= 600;
        boolean home = settingsGame == null && !settingsPage && !usersPage;   // Home never scrolls up or down: its games are one row that scrolls sideways
        splitScroll = null;
        // A wide window (a phone sideways, a tablet): Home, a game's page and Settings are full width and the page itself does not scroll; the two pages are a left column
        // (back, the game or "Settings", the list of sections) and a right pane that scrolls on its own (newPane). The Advanced switches page keeps the scrolling page
        LinearLayout content = home || wide && !advancedOpen && !usersPage ? Ui.page(this, frame, 4000, false, true) : Ui.page(this, frame, 640);
        poppedText = null;
        if (settingsGame != null) for (Game x : Game.load(this)) if (x.gameDir.equals(settingsGame.gameDir)) { settingsGame = x; break; }   // its folders as they are now (Folders, Import pack)
        if (advancedOpen) { accessCard = null; gameBox = null; overlayRow = null; AdvancedPage.build(this, content, advancedTitleId, advancedName, this::closeAdvanced); }
        else if (settingsGame != null) { accessCard = null; gameBox = null; overlayRow = null; GameSettings.build(this, content, settingsGame, this::gameSettingsAgain, () -> page(false)); }
        else if (usersPage) { accessCard = null; gameBox = null; overlayRow = null; UsersUi.build(this, content, usersEdit); }
        else if (settingsPage) buildSettings(content);
        else buildHome(content);
        hint = new HintBar(this);
        FrameLayout.LayoutParams hl = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.END);   // the corner the pages keep free (newPane)
        hl.bottomMargin = dp(8);
        hl.setMarginEnd(dp(20));
        frame.addView(hint, hl);
        homeShown = home && !advancedOpen;
        hintUpdate();
        bananaTaps(frame);
        noFocusTint(frame);
        if (settingsGame != null || settingsPage || usersPage || advancedOpen) {
            boolean pane = paneNext;
            paneNext = false;
            frame.post(() -> {   // a controller (not touch mode): the focus starts on the page's selected tab, else its first row (Home: refresh puts it on the first tile)
                if (frame.isInTouchMode()) return;
                if (pane) { paneFocus(); return; }
                if (getCurrentFocus() != null && frame.hasFocus()) return;
                View v = PadFocus.first(PadFocus.focusables(frame));
                if (v != null) v.requestFocus();
            });
        }
    }

    /**
     * A controller or keyboard gives the focus to the outermost view that takes it (a page's scroll view), and Android paints the whole screen with its focus
     * highlight: a yellow tint. The pages draw their own banana ring on tiles and rows, so the default highlight is off everywhere, and the scroll views that
     * only hold the page (they never take a tap) leave the focus to the tiles and rows
     */
    private static void noFocusTint(View v) {
        PadFocus.styleChoice(v);
        v.setDefaultFocusHighlightEnabled(false);
        if (v instanceof android.widget.ScrollView || v instanceof android.widget.HorizontalScrollView) v.setFocusable(false);
        if (v instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) v).getChildCount(); i++) noFocusTint(((ViewGroup) v).getChildAt(i));
    }

    /**
     * A tap on the page where nothing is (no button, no card, no text row with a background) pops the banana behind it (BananaBackgroundView.popAt). The page's
     * ScrollView gets only the touches no child took, and this never takes one: scrolling goes on, and a drag is not a tap.
     */
    private void bananaTaps(FrameLayout frame) {
        android.widget.ScrollView scroll = pageScroll();
        if (scroll == null) return;
        scroll.setOnTouchListener(popListener(scroll));
    }

    /**
     * The touch listener that pops a banana at a tap where nothing is: on the page's scroll view, and on Home's sideways row, which covers the page and takes
     * every touch (it is a scroll view too). It never takes a touch itself: scrolling goes on, and a drag is not a tap
     */
    private View.OnTouchListener popListener(ViewGroup root) {
        final float slop = android.view.ViewConfiguration.get(this).getScaledTouchSlop();
        final float[] down = new float[3];   // x, y, whether a tap may still follow (1)
        return (v, e) -> {
            switch (e.getActionMasked()) {
                case android.view.MotionEvent.ACTION_DOWN:
                    down[0] = e.getX(); down[1] = e.getY(); down[2] = emptyAt(root, e.getX(), e.getY()) ? 1 : 0;
                    break;
                case android.view.MotionEvent.ACTION_MOVE:
                    if (Math.abs(e.getX() - down[0]) > slop || Math.abs(e.getY() - down[1]) > slop) down[2] = 0;
                    break;
                case android.view.MotionEvent.ACTION_UP:
                    if (down[2] == 1 && e.getEventTime() - e.getDownTime() < android.view.ViewConfiguration.getLongPressTimeout()) {
                        int[] a = new int[2], b = new int[2];
                        v.getLocationInWindow(a);
                        bananas.getLocationInWindow(b);
                        bananas.popAt(e.getX() + a[0] - b[0], e.getY() + a[1] - b[1]);
                    }
                    down[2] = 0;
                    break;
                default:
                    down[2] = 0;
            }
            return false;
        };
    }

    /** No view with a background (a card, a row, a button) is at this point of the scroll view: the bananas show there */
    private static boolean emptyAt(ViewGroup root, float x, float y) {
        for (int i = root.getChildCount() - 1; i >= 0; i--) {
            View c = root.getChildAt(i);
            float cx = x + root.getScrollX() - c.getLeft(), cy = y + root.getScrollY() - c.getTop();
            if (cx < 0 || cy < 0 || cx >= c.getWidth() || cy >= c.getHeight() || c.getVisibility() != View.VISIBLE) continue;
            if (c.getBackground() != null) return false;
            if (c instanceof ViewGroup && !emptyAt((ViewGroup) c, cx, cy)) return false;
        }
        return true;
    }

    private String poppedLine(long n) { return "Bananas Popped: " + java.text.NumberFormat.getIntegerInstance().format(n); }

    /** The player wiki (its pages are written and kept up to date on the project's site, so the app links to it and keeps no copy) */
    static final String WIKI_URL = "https://git.eden-emu.dev/Wick3dPhant0m/BananaNative/wiki";

    // ---- Home: the games as one row of artwork tiles, a dock of round buttons under it, and under the dock what is selected (as the console's home screen) ----

    /** What a tile says to the dock's label: the game's name, its state (a TextView kept out of sight, the check writes it) and what the state's chip does */
    static final class TileInfo {
        final String name;
        final TextView st;
        final View.OnClickListener open;
        View ov;   // the state over the picture
        ProgressRing badge, ring;   // the small corner ring (something checked or updated in the background), the big ring (the game is being prepared)
        boolean work;   // the game is being prepared (workTile): the ring shows the job's progress
        boolean experimental;
        TextView sub;   // the grid's and the list's second line (HomeLayout.caption)
        String version, workLine;   // the game's version once read; the step of the job being prepared
        Game game;   // null: a game not listed yet (its job only) or a sample tile
        ImageView mark;   // the corner badge: an update waits, or the game needs something before it plays
        Ui.Action act;   // what the game needs first (check sets its label and click), else Play
        Runnable update;   // the update the game can do without, null: none
        HomeChecks.Entry<HomeState> check;
        Runnable recheck;   // checks this game again on its tile (check), null: no check
        TileInfo(String name, TextView st, View.OnClickListener open) { this.name = name; this.st = st; this.open = open; }
    }

    private View selectedTile;
    private View addFab;   // Add game, the first button of the top bar
    private TextView sortButton;   // beside the page's name: how the games are ordered (askSort)
    private LinearLayout about;   // under the row: the selected game's name, version and state, and its buttons (aboutUpdate)
    private LinearLayout dockRow;
    private TextView userButton;

    private void buildHome(LinearLayout content) {
        Ondevice.closeSheet();   // its card goes back to the page being built
        overlayRow = null;
        selectedTile = null;
        LinearLayout top = Ui.row(this);   // the page's name at the left; Add game, the wiki, Settings and the user in the top right corner
        TextView title = Ui.title(this, Tx.s(R.string.home_games));
        title.setAccessibilityHeading(true);
        title.setPadding(dp(4), 0, 0, 0);
        top.addView(title);
        sortButton = Ui.text(this, "", 14, R.color.bn_text_2, 600);
        sortButton.setGravity(Gravity.CENTER_VERTICAL);
        sortButton.setMinHeight(dp(40));
        sortButton.setPadding(dp(12), 0, dp(12), 0);
        sortButton.setBackground(Ui.ripple(this, Ui.round(0, dp(12), 0, 0)));
        sortButton.setFocusable(true);
        sortButton.setClickable(true);
        sortButton.setOnClickListener(v -> askSort());
        LinearLayout.LayoutParams sl = Ui.wrap();
        sl.setMarginStart(dp(10));
        top.addView(sortButton, sl);
        TextView kindChip = buildKindChip();   // Preview or Hotfix: this build is not a weekly release
        if (kindChip != null) { LinearLayout.LayoutParams kl = Ui.wrap(); kl.setMarginStart(dp(12)); top.addView(kindChip, kl); }
        boolean narrow = getResources().getConfiguration().screenWidthDp < 600;
        checksLine = Ui.small(this, "");   // in the top row's free space, so that the tiles do not change their size when it comes and goes; a narrow screen has none: a line of its own
        checksLine.setPadding(dp(narrow ? 4 : 12), 0, dp(4), 0);
        checksLine.setMaxLines(1);
        checksLine.setEllipsize(android.text.TextUtils.TruncateAt.END);
        top.addView(narrow ? new View(this) : checksLine, new LinearLayout.LayoutParams(0, narrow ? 1 : ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        LinearLayout actions = narrow ? Ui.row(this) : top;
        if (narrow) actions.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
        actions.addView(dock(), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(48)));
        content.addView(top, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(52)));
        if (narrow) {
            content.addView(actions, Ui.fill());
            content.addView(checksLine, Ui.fill());
        }
        homeTop = top;
        if (!BuildConfig.NX_MOVED_TO.isEmpty()) Ui.add(content, movedCard(), 8);   // the project's hand-over: never dismissed, in every language
        accessCard = accessCard();
        Ui.add(content, accessCard, 8);
        Ondevice.attach(this);   // a game being prepared: its tile carries the ring, the card is only in the job's sheet (never added to Home)
        fixGap(content, Ui.GAP);
        gameBox = new LinearLayout(this);
        gameBox.setOrientation(LinearLayout.VERTICAL);
        gameBox.setClipChildren(false);
        content.addView(gameBox, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));   // the games take the height between the top row and what is said about the selected one
        about = new LinearLayout(this);
        about.setOrientation(LinearLayout.VERTICAL);
        about.setVisibility(View.GONE);
        content.addView(about, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        refresh();
    }

    /** A small chip beside the page's name for a preview ("Preview", the warning tint) or a hotfix or critical build ("Hotfix"); null for a weekly release and a test build (BuildKind) */
    private TextView buildKindChip() {
        String kind = Prefs.buildKind();
        boolean preview = "preview".equals(kind);
        if (!preview && !BuildKind.isHotfix(kind)) return null;
        TextView t = Ui.chip(this, Tx.s(preview ? R.string.settings_channel_preview : R.string.settings_channel_hotfix));
        if (preview) {
            t.setBackground(Ui.round(Ui.col(this, R.color.bn_warn_tint), dp(999), 0, 0));
            t.setTextColor(Ui.col(this, R.color.bn_text));
        }
        return t;
    }

    /** The dock: round buttons, all in one neutral colour (yellow is for what a page is for: Play): Add game, the player wiki, Settings, and at the end the user games start with (its picture, as the profile icon of a console's home) */
    private View dock() {
        dockRow = new LinearLayout(this);
        dockRow.setOrientation(LinearLayout.HORIZONTAL);
        dockRow.setGravity(Gravity.CENTER_VERTICAL);
        userButton = Ui.text(this, "", 16, R.color.bn_on_leaf, 800);
        userButton.setGravity(Gravity.CENTER);
        userButton.setIncludeFontPadding(false);
        styleUserButton();
        userButton.setForeground(ring(999, false));
        userButton.setContentDescription(Tx.s(R.string.common_users));
        userButton.setTooltipText(Tx.s(R.string.common_users));
        userButton.setFocusable(true);
        userButton.setClickable(true);
        userButton.setOnClickListener(v -> openUsers());
        LinearLayout.LayoutParams up = new LinearLayout.LayoutParams(dp(42), dp(42));
        up.leftMargin = up.rightMargin = dp(4);
        addFab = dockButton(R.drawable.ic_add, Tx.s(R.string.home_add_game), false, v -> addGame());
        dockRow.addView(addFab);
        dockRow.addView(dockButton(R.drawable.ic_rescan, Tx.s(R.string.home_rescan_games), false, v -> lookForGames(GamesFolder.Trigger.LOOK, null, true)));
        dockRow.addView(dockButton(R.drawable.ic_wiki, Tx.s(R.string.settings_player_wiki), false, v -> openLink(WIKI_URL)));
        settingsButton = dockButton(R.drawable.ic_settings, Tx.s(R.string.home_settings), false, v -> { settingsShown = Updater.dot(this) ? Section.UPDATES : Section.PICTURE; page(true); });   // with the update dot: at the updates
        FrameLayout sb = new FrameLayout(this);   // the button with the update dot in its corner
        sb.setLayoutParams(settingsButton.getLayoutParams());
        settingsButton.setLayoutParams(new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        sb.addView(settingsButton);
        updateDot = new View(this);
        updateDot.setBackground(Ui.round(Ui.col(this, R.color.bn_banana_deep), dp(999), Ui.col(this, R.color.bn_bg), dp(2)));
        FrameLayout.LayoutParams dl = new FrameLayout.LayoutParams(dp(11), dp(11), android.view.Gravity.TOP | android.view.Gravity.END);
        sb.addView(updateDot, dl);
        dockRow.addView(sb);
        dockRow.addView(userButton, up);
        refreshUpdateDot();
        return dockRow;
    }

    /** The first letter of the user games start with */

    /** The dock's user button: the picture of the user games start with (an emoji on its colour) */
    private void styleUserButton() {
        if (userButton != null) UsersUi.styleButton(this, userButton);
    }

    /** The dock's update dot: shown while Updater.dot says so; the button then also says it to TalkBack */
    private void refreshUpdateDot() {
        if (updateDot == null) return;
        boolean on = Updater.dot(this);
        updateDot.setVisibility(on ? View.VISIBLE : View.GONE);
        UpdateCheck.Update p = Updater.waiting;
        settingsButton.setContentDescription(Tx.s(R.string.home_settings) + (on && p != null ? ", " + Tx.s(R.string.settings_update_ready, p.label()) : ""));
    }

    /** A check stored its results (Updater.changed): the dot, and the Updates rows when Settings shows */
    private void updatesChanged() {
        if (settingsPage && settingsGame == null) Updater.seen(this);
        refreshUpdateDot();
        if (updateRow != null) updateRow.value(Updater.versionText(this));
        if (channelRow != null) channelRow.value(Updater.channelValue(Prefs.updateChannel(this)));
    }

    private View dockButton(int drawable, String name, boolean accent, View.OnClickListener l) {
        ImageView b = new ImageView(this);
        b.setImageDrawable(Ui.icon(this, drawable, accent ? R.color.bn_on_banana : R.color.bn_text));
        b.setPadding(dp(10), dp(10), dp(10), dp(10));
        b.setBackground(Ui.round(accent ? Ui.col(this, R.color.bn_banana) : Ui.col(this, R.color.bn_card), dp(999), accent ? 0 : Ui.col(this, R.color.bn_card_stroke), accent ? 0 : dp(1)));
        b.setForeground(ring(999, false));
        b.setContentDescription(name);
        b.setTooltipText(name);
        b.setTag(name);
        b.setFocusable(true);
        b.setClickable(true);
        b.setOnClickListener(l);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(dp(42), dp(42));
        lp.leftMargin = lp.rightMargin = dp(4);
        b.setLayoutParams(lp);
        return b;
    }

    /** A banana ring (focused, or selected when withSelected) over a view, and a dim wash while it is pressed */
    android.graphics.drawable.Drawable ring(int radiusDp, boolean withSelected) {
        android.graphics.drawable.StateListDrawable s = new android.graphics.drawable.StateListDrawable();
        android.graphics.drawable.Drawable on = Ui.round(0, dp(radiusDp), Ui.col(this, R.color.bn_banana_deep), Ui.dp(this, 3.5f));
        s.addState(new int[]{android.R.attr.state_focused}, on);
        if (withSelected) s.addState(new int[]{android.R.attr.state_selected}, on);
        s.addState(new int[]{android.R.attr.state_pressed}, Ui.round(0x22000000, dp(radiusDp), 0, 0));
        return s;
    }

    /** The tile the focus or a touch is on: it grows */
    private void selectTile(View t) { selectTile(t, true); }

    /** The tile the focus or a swipe is on grows; with centre, a sideways row also moves so it is in the middle (not just near the edge, then jumping to the next) */
    void selectTile(View t, boolean centre) {
        if (t != null && centre && t.getParent() instanceof LinearLayout && t.getParent().getParent() instanceof android.widget.HorizontalScrollView && t.getTag() instanceof TileInfo) {
            android.widget.HorizontalScrollView hs = (android.widget.HorizontalScrollView) t.getParent().getParent();
            int to = Math.max(0, t.getLeft() + t.getWidth() / 2 - hs.getWidth() / 2);
            if (hs.getWidth() > 0 && Math.abs(to - hs.getScrollX()) > dp(2)) hs.smoothScrollTo(to, 0);
        }
        if (t == selectedTile) { aboutUpdate(); return; }
        View old = selectedTile;
        if (old != null) old.setSelected(false);
        selectedTile = t;
        Object first = t == null ? null : t.getTag();
        if (first instanceof TileInfo) first = ((TileInfo) first).check;
        Background.STATE.prefer(first);
        Background.CODE.prefer(first);
        if (t != null) t.setSelected(true);
        topFocus();
        aboutUpdate();
        // The selected tile grows
        ViewGroup row = (ViewGroup) (t != null ? t.getParent() : old != null ? old.getParent() : null);
        if (row == null || layoutNow != HomeLayout.ROW) return;   // only the sideways row grows the selected tile; the grid and the list have the ring
        int sel = t == null ? -1 : row.indexOfChild(t);
        final float[] grow = {1.14f};   // only the selected tile is big, the others stay as they are
        for (int k = 0; k < row.getChildCount(); k++) {
            View c = row.getChildAt(k);
            if (!(c.getTag() instanceof TileInfo)) continue;
            int d = sel < 0 ? 99 : Math.abs(k - sel);
            float f = d < grow.length ? grow[d] : 1f;
            c.animate().scaleX(f).scaleY(f).translationZ(d < grow.length ? dp(10) : 0).setDuration(140).start();
        }
    }

    /**
     * What a tile shows of its game's state: a badge in the corner, never words over the cover (they are under the row, in the grid's and the list's second line, and in
     * the tile's description). A game that plays and has an update: an arrow; one something is made or checked for in the background: a small ring; one that needs
     * something before it plays: a tool on a dimmed cover. Ready shows nothing
     */
    // What a tile's state is, as a value the launcher compares (the words are in the app's language and never matched): ST_SOFT a note (it plays: a small badge),
    // ST_WORKING something is being made (a ring), ST_HIDDEN nothing to say (Ready, Checking…). No flag: it needs something first (the dimmed cover)
    static final int ST_SOFT = 1, ST_WORKING = 2, ST_HIDDEN = 4;

    /** Sets a tile's state words and colour and remembers the kind of state it is (ST_*) */
    private static void state(TextView t, CharSequence words, int colorRes, int kind) {
        Ui.status(t, words, colorRes);
        t.setTag(kind);
    }

    static int kindOf(TextView t) { return t.getTag() instanceof Integer ? (Integer) t.getTag() : 0; }

    private final java.util.Map<TextView, Float> shaderProgress = new java.util.WeakHashMap<>();   // a card's background shader update: done / total (none: not known)

    /** A tile's state words, without the dot Ui.status puts before them; empty when there is nothing to say (Ready) */
    static String stateWords(TileInfo ti) {
        if ((kindOf(ti.st) & ST_HIDDEN) != 0) return "";
        return ti.st.getText().toString().replaceFirst("^[\\u25CF\\u2022\\s]+", "").trim();
    }

    private void overlay(TileInfo ti) {
        if (ti.work || ti.ov == null) return;   // a game that is being prepared: workTick draws it; ours: Switch2Home draws its own tiles
        int kind = kindOf(ti.st);
        String s = stateWords(ti);
        boolean soft = (kind & ST_SOFT) != 0, working = (kind & ST_WORKING) != 0, quiet = s.isEmpty();
        ti.ov.setBackground(Ui.round(0x80000000, dp(22), 0, 0));
        ti.ov.setVisibility(quiet || soft ? View.GONE : View.VISIBLE);   // the dimmed cover: it does not play as it is
        ti.badge.setVisibility(!quiet && working ? View.VISIBLE : View.GONE);
        if (!quiet && working) {
            Float p = shaderProgress.get(ti.st);
            ti.badge.set(p == null ? -1f : p);
            ti.badge.setContentDescription(s);
        }
        ti.mark.setVisibility(!quiet && !working ? View.VISIBLE : View.GONE);
        ti.mark.setImageDrawable(Ui.icon(this, soft ? R.drawable.ic_update : R.drawable.ic_build, R.color.bn_on_banana));
        View tile = (View) ti.ov.getParent();
        if (tile != null) tile.setContentDescription(ti.name + (ti.experimental ? ", " + Tx.s(R.string.game_experimental) : "") + (quiet ? "" : ", " + s));
        if (selected() == ti) aboutUpdate();
    }

    /** The selected tile's game (the grid's and the list's item carries its tile's), null: none */
    private TileInfo selected() { return selectedTile != null && selectedTile.getTag() instanceof TileInfo ? (TileInfo) selectedTile.getTag() : null; }

    /** What the main button and the controller's A do with a game: its job's progress while it is prepared, what it needs first, else Play */
    private void primary(TileInfo ti) {
        if (ti.work) Ondevice.sheet(this);
        else if (ti.act != null) ti.act.performClick();
        else ti.open.onClick(selectedTile);
    }

    private String aboutKey = "";

    /**
     * Under the row: the selected game's name, its version and state in words, and its buttons: Play (or what the game needs first), Update when it has one it can do
     * without, Options (the game's page) and the menu of the rest. The row of tiles only: the grid and the list have the words under each game and open its page on a tap
     */
    private void aboutUpdate() {
        if (about == null) return;
        TileInfo ti = layoutNow == HomeLayout.ROW ? selected() : null;
        if (ti == null || moveId != null) { about.setVisibility(moveId != null && ti != null ? View.INVISIBLE : View.GONE); aboutKey = ""; return; }
        String words = ti.work ? ti.workLine == null ? Tx.s(R.string.common_preparing) : ti.workLine : stateWords(ti);
        String label = ti.work ? Tx.s(R.string.home_show_progress) : ti.act != null && ti.act.label.length() > 0 ? ti.act.label.getText().toString() : Tx.s(R.string.common_play);
        boolean ready = !ti.work && (kindOf(ti.st) & (ST_HIDDEN | ST_SOFT)) != 0;
        String line = (ti.version == null || ti.version.isEmpty() ? "" : ti.version + "  ·  ") + (words.isEmpty() ? Tx.s(R.string.home_ready) : words);
        about.setVisibility(View.VISIBLE);
        if (about.getChildCount() > 0 && about.getTag() == ti) ((TextView) about.getChildAt(1)).setText(line);   // a count that goes on: the words only
        String key = System.identityHashCode(ti) + label + (ti.update != null) + ready;
        if (key.equals(aboutKey)) return;
        aboutKey = key;
        View had = about.findFocus();
        int at = had == null ? -1 : ((ViewGroup) had.getParent()).indexOfChild(had);
        boolean tall = getResources().getConfiguration().screenWidthDp < 600;
        about.removeAllViews();
        about.setTag(ti);
        about.setPadding(dp(4), dp(4), dp(4), dp(tall ? 56 : 12));
        TextView name = Ui.text(this, ti.name, 22, R.color.bn_text, 800);
        name.setMaxLines(tall ? 2 : 1);
        name.setTextAlignment(View.TEXT_ALIGNMENT_VIEW_START);   // a Latin name on a right-to-left page too
        name.setEllipsize(android.text.TextUtils.TruncateAt.END);
        about.addView(name, Ui.fill());
        TextView sub = Ui.small(this, line);
        sub.setTextSize(14);
        sub.setMaxLines(tall ? 2 : 1);
        sub.setEllipsize(android.text.TextUtils.TruncateAt.END);
        Ui.add(about, sub, 1);
        LinearLayout b = Ui.row(this);
        android.widget.Button go = Ui.button(this, label, Ui.Kind.PRIMARY, v -> primary(ti));
        if (ready) {
            go.setCompoundDrawablesRelativeWithIntrinsicBounds(Ui.icon(this, R.drawable.ic_play, R.color.bn_on_banana), null, null, null);
            go.setCompoundDrawablePadding(dp(4));
            go.setPadding(dp(16), 0, dp(24), 0);
        }
        b.addView(go);
        if (ti.update != null && !ti.work) button(b, Ui.button(this, Tx.s(R.string.settings_update), Ui.Kind.TONAL, v -> ti.update.run()));
        if (ti.game != null) {
            button(b, Ui.button(this, Tx.s(R.string.home_options), Ui.Kind.TONAL, v -> manage(ti.game)));
            ImageView more = Ui.iconButton(this, R.drawable.ic_more, Tx.s(R.string.home_more), Ui.Kind.TONAL, v -> optionsMenu(ti.game));
            button(b, more);
            more.getLayoutParams().width = more.getLayoutParams().height = dp(48);
        }
        Ui.add(about, b, 10, Ui.wrap());
        noFocusTint(about);
        aboutFocus(b);
        if (at >= 0 && !b.isInTouchMode()) b.getChildAt(Math.min(at, b.getChildCount() - 1)).requestFocus();   // a controller on the buttons stays there
    }

    private LinearLayout homeTop;   // Home's top row: the order, Add game, the wiki, Settings, the player

    /**
     * The controller's ways in the top row: Left and Right along its buttons, ending at the outer ones, and Down to the selected game. The nearest-view search took a game's
     * tile for the next view to the right of the order's button, and went Down to the tile under the button; either selected another game
     */
    private void topFocus() {
        if (homeTop == null) return;
        java.util.ArrayList<View> l = new java.util.ArrayList<>();
        focusRow(homeTop, l);
        if (dockRow != null && dockRow.getParent() != homeTop) focusRow(dockRow, l);
        for (View v : l) if (v.getId() == View.NO_ID) v.setId(View.generateViewId());
        boolean rtl = getResources().getConfiguration().getLayoutDirection() == View.LAYOUT_DIRECTION_RTL;
        for (int k = 0; k < l.size(); k++) {
            int before = l.get(Math.max(0, k - 1)).getId(), after = l.get(Math.min(l.size() - 1, k + 1)).getId();
            l.get(k).setNextFocusLeftId(rtl ? after : before);
            l.get(k).setNextFocusRightId(rtl ? before : after);
        }
        boolean down = layoutNow == HomeLayout.ROW && selectedTile != null && (accessCard == null || accessCard.getVisibility() != View.VISIBLE);
        if (down && selectedTile.getId() == View.NO_ID) selectedTile.setId(View.generateViewId());
        for (View v : l) v.setNextFocusDownId(down ? selectedTile.getId() : View.NO_ID);
    }

    /** The focusable views shown in v, in their order */
    private static void focusRow(View v, java.util.List<View> to) {
        if (v.getVisibility() != View.VISIBLE) return;
        if (v.isFocusable() && v.isClickable()) { to.add(v); return; }
        if (v instanceof ViewGroup) for (int k = 0; k < ((ViewGroup) v).getChildCount(); k++) focusRow(((ViewGroup) v).getChildAt(k), to);
    }

    private final int goId = View.generateViewId();   // the first button under the row

    /**
     * The controller's ways between the row and the buttons: Down from the selected game to the first button, Up from any of them back to that game, and the outer
     * buttons end the line. Android's nearest-view search went to the button under the tile's middle ("more"), and from there sideways to a tile, which selected that game
     */
    private void aboutFocus(LinearLayout b) {
        View first = b.getChildAt(0), last = b.getChildAt(b.getChildCount() - 1);
        first.setId(goId);
        if (last != first) last.setId(View.generateViewId());
        boolean rtl = getResources().getConfiguration().getLayoutDirection() == View.LAYOUT_DIRECTION_RTL;
        (rtl ? last : first).setNextFocusLeftId((rtl ? last : first).getId());
        (rtl ? first : last).setNextFocusRightId((rtl ? first : last).getId());
        if (selectedTile == null) return;
        if (selectedTile.getId() == View.NO_ID) selectedTile.setId(View.generateViewId());
        selectedTile.setNextFocusDownId(goId);
        for (int k = 0; k < b.getChildCount(); k++) b.getChildAt(k).setNextFocusUpId(selectedTile.getId());
    }

    private void button(LinearLayout row, View b) {
        LinearLayout.LayoutParams lp = Ui.wrap();
        lp.setMarginStart(dp(8));
        row.addView(b, lp);
    }

    /** The Ondevice card is added without a margin: give it the cards' gap */
    private void fixGap(LinearLayout col, int gapDp) {
        for (int k = 1; k < col.getChildCount(); k++) {
            View v = col.getChildAt(k);
            ViewGroup.LayoutParams p = v.getLayoutParams();
            if (p instanceof LinearLayout.LayoutParams && ((LinearLayout.LayoutParams) p).topMargin == 0) ((LinearLayout.LayoutParams) p).topMargin = dp(gapDp);
        }
    }

    /** "Updates are moving to a new lead maintainer": a permanent card, only in a build made with -PnxMovedTo (the last release of the old signing key); its button opens that page */
    private View movedCard() {
        LinearLayout c = Ui.card(this);
        c.setBackground(Ui.round(Ui.col(this, R.color.bn_warn_tint), dp(20), Ui.col(this, R.color.bn_banana_deep), dp(1)));
        c.addView(Ui.heading(this, Tx.s(R.string.home_moved_title)));
        Ui.add(c, Ui.body(this, Tx.s(R.string.home_moved_body)), 4);
        Ui.add(c, Ui.button(this, Tx.s(R.string.home_moved_open), Ui.Kind.PRIMARY, v -> openLink(BuildConfig.NX_MOVED_TO)), 14, Ui.wrap());
        return c;
    }

    private View accessCard() {
        LinearLayout c = Ui.card(this);
        c.setBackground(Ui.round(Ui.col(this, R.color.bn_warn_tint), dp(20), Ui.col(this, R.color.bn_banana_deep), dp(1)));
        c.addView(Ui.heading(this, Tx.s(R.string.home_allow_file_access)));
        Ui.add(c, Ui.body(this, Tx.s(R.string.home_needed_to_read_a_dump)), 4);
        Ui.add(c, Ui.button(this, Tx.s(R.string.home_allow), Ui.Kind.PRIMARY, v -> openAccessSettings()), 14, Ui.wrap());
        return c;
    }

    // ---- Settings page ----

    /**
     * The sections of Settings in the list's order, each a page of its own. Picture, Speed and Controls are tabs of a game's page too (GameSettings), with the same names and
     * their rows in the same order, so a setting is found in the same place for every game and for one
     */
    private enum Section {
        PICTURE("🖼️", R.string.game_picture), SPEED("⚡", R.string.game_speed), CONTROLS("🕹️", R.string.common_controls),
        PLAYING("▶️", R.string.settings_group_playing),
        GENERAL("⚙️", R.string.settings_group_general), STORAGE("💾", R.string.settings_storage), UPDATES("🔄", R.string.settings_group_updates),
        HELP("🛟", R.string.settings_group_help), ADVANCED("🧪", R.string.settings_advanced);

        final String emoji;
        final int label;

        Section(String emoji, int label) { this.emoji = emoji; this.label = label; }

        /** The defaults every game takes and its own page can change; the other sections are about the app */
        boolean everyGame() { return compareTo(PLAYING) <= 0; }
    }

    /** A section's page as built: its cards one under the other, and the names of its rows, which the list of sections shows under the section's */
    private static final class SectionPage {
        final LinearLayout view;
        final List<String> rows = new ArrayList<>();
        private LinearLayout card;

        SectionPage(android.content.Context c) { view = new LinearLayout(c); view.setOrientation(LinearLayout.VERTICAL); }

        /** The rows after this go into a card of their own, under this label */
        void group(int label) {
            Ui.add(view, Ui.section(view.getContext(), Tx.s(label)), view.getChildCount() == 0 ? 4 : Ui.SECTION_GAP);
            card = Ui.add(view, Ui.listCard(view.getContext()), 8);
        }

        Ui.Setting add(Ui.Setting s) { rows.add(s.title.getText().toString()); return belongs(s); }

        /** A row that is part of the one above it, or only there at times: the list of sections does not name it */
        Ui.Setting belongs(Ui.Setting s) {
            if (card == null) card = Ui.add(view, Ui.listCard(view.getContext()), 8);
            card.addView(s.view);
            return s;
        }

        /** A small line under the cards */
        void note(String s) {
            TextView t = Ui.add(view, Ui.small(view.getContext(), s), 6);
            t.setTextSize(12);
            t.setPadding(Ui.dp(view.getContext(), 4), 0, Ui.dp(view.getContext(), 4), 0);
        }
    }

    private void buildSettings(LinearLayout target) {
        java.util.Map<Section, SectionPage> pages = settingsPages();
        if (getResources().getConfiguration().screenWidthDp < 600) { narrowSettings(target, pages); return; }
        LinearLayout body = new LinearLayout(this);   // wide: the sections at the left, the picked one's page at the right
        body.setOrientation(LinearLayout.HORIZONTAL);
        target.addView(body, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        SectionList left = new SectionList(this);
        android.widget.ScrollView ls = new android.widget.ScrollView(this);
        ls.setVerticalScrollBarEnabled(false);
        ls.setVerticalFadingEdgeEnabled(true);   // where even the tight list is too long (a large font): its last line fades out, so the player sees that it goes on
        ls.setFadingEdgeLength(dp(48));
        ls.addView(left);
        body.addView(ls, new LinearLayout.LayoutParams(dp(200), ViewGroup.LayoutParams.MATCH_PARENT));
        LinearLayout top = Ui.row(this);
        top.addView(Ui.back(this, v -> page(false)));
        TextView title = Ui.text(this, Tx.s(R.string.home_settings), 20, R.color.bn_text, 800);
        title.setAccessibilityHeading(true);
        title.setPaddingRelative(dp(10), 0, 0, 0);
        top.addView(title);
        top.setPadding(0, 0, 0, dp(4));
        left.addView(top);
        for (Section s : pages.keySet()) {
            if (s == Section.PICTURE || s == Section.GENERAL) left.caption(Tx.s(s.everyGame() ? R.string.settings_every_game : R.string.settings_app));
            TextView n = Ui.navItem(this, s.emoji, Tx.s(s.label), s == settingsShown, v -> { if (paneEnter(v, s == settingsShown)) return; settingsShown = s; build(); });
            n.setMinHeight(dp(SectionList.TIGHT));
            left.addView(n);
        }
        newPane(body).addView(pages.get(settingsShown).view);   // (the list at the left says the section)
    }

    /**
     * The sections at the left of a wide window, all in sight: a phone on its side is too low for them with their captions, so there the captions give way to a line between
     * the two groups, and the rows to the height that is left (ROW down to TIGHT dp). Heights only: nothing is set while measuring, so no second layout pass
     */
    private static final class SectionList extends ViewGroup {
        static final int ROW = 38, TIGHT = 32;
        private final java.util.List<View> captions = new java.util.ArrayList<>();
        private View line;   // between the groups, in place of the second caption

        SectionList(android.content.Context c) { super(c); }

        void caption(CharSequence words) {
            if (!captions.isEmpty()) {
                line = new View(getContext());
                line.setBackground(new android.graphics.drawable.InsetDrawable(new android.graphics.drawable.ColorDrawable(Ui.col(getContext(), R.color.bn_card_stroke)), Ui.dp(getContext(), 12), Ui.dp(getContext(), 4), Ui.dp(getContext(), 12), Ui.dp(getContext(), 4)));
                addView(line);
            }
            TextView t = Ui.section(getContext(), words);
            t.setPaddingRelative(Ui.dp(getContext(), 12), Ui.dp(getContext(), 10), 0, 0);
            captions.add(t);
            addView(t);
        }

        /** Every child at its height: the captions or the line, the rows at least row px high (a name on two lines keeps its own height). The sum */
        private int measure(int width, boolean words, int row) {
            int w = MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY), sum = 0;
            for (int i = 0; i < getChildCount(); i++) {
                View c = getChildAt(i);
                boolean caption = captions.contains(c);
                int h = -1;
                if (caption && !words || c == line && words) h = 0;
                else if (c == line) h = Ui.dp(getContext(), 9);
                else c.measure(w, MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED));
                if (h < 0 && !caption && c.getMeasuredHeight() < row) h = row;
                if (h >= 0) c.measure(w, MeasureSpec.makeMeasureSpec(h, MeasureSpec.EXACTLY));
                sum += c.getMeasuredHeight();
            }
            return sum;
        }

        @Override protected void onMeasure(int wSpec, int hSpec) {
            int w = MeasureSpec.getSize(wSpec), room = MeasureSpec.getSize(hSpec), row = Ui.dp(getContext(), ROW);   // (a scroll view says its own height with UNSPECIFIED)
            int h = measure(w, true, row);
            if (room > 0 && h > room) {
                h = measure(w, false, row);
                int rows = Section.values().length;
                if (h > room) h = measure(w, false, row - (h - room + rows - 1) / rows);
            }
            setMeasuredDimension(w, h);
        }

        @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {
            int y = 0;
            for (int i = 0; i < getChildCount(); i++) { View c = getChildAt(i); c.layout(0, y, r - l, y + c.getMeasuredHeight()); y += c.getMeasuredHeight(); }
        }
    }

    /** A narrow window: first the list of sections, each with what is in it (one tap opens one), then the section's page under a header whose Back returns to the list */
    private void narrowSettings(LinearLayout target, java.util.Map<Section, SectionPage> pages) {
        if (settingsOpen != null) {
            target.addView(Ui.header(this, Ui.back(this, v -> { settingsOpen = null; build(); placePop(); }), Tx.s(settingsOpen.label), null));
            target.addView(pages.get(settingsOpen).view);
            return;
        }
        target.addView(Ui.header(this, Ui.back(this, v -> page(false)), Tx.s(R.string.settings_settings), null));
        LinearLayout list = null;
        for (Section s : pages.keySet()) {
            if (s == Section.PICTURE || s == Section.GENERAL) {
                Ui.add(target, Ui.section(this, Tx.s(s.everyGame() ? R.string.settings_every_game : R.string.settings_app)), s.everyGame() ? 4 : Ui.SECTION_GAP);
                list = Ui.add(target, Ui.listCard(this), 8);
            }
            Ui.Setting row = new Ui.Setting(this, s.emoji, Tx.s(s.label), v -> { placePush(); settingsOpen = settingsShown = s; build(); }).chevron(this);   // (a fold opened shows the same section)
            row.value(s == Section.UPDATES ? Updater.versionText(this) : String.join(", ", pages.get(s).rows));
            row.value.setMaxLines(s == Section.UPDATES ? 2 : 1);   // a waiting update is a second line
            if (s == Section.UPDATES) updatesLine = row;
            list.addView(row.view);
        }
    }

    /** A row that opens a list of choices and shows the picked one's name, without its explanation in brackets; about: what the setting does, said in the list (null: nothing) */
    private Ui.Setting choiceRow(String emoji, int title, String about, String[] names, java.util.function.IntSupplier cur, java.util.function.IntConsumer set) {
        Ui.Setting row = new Ui.Setting(this, emoji, Tx.s(title), null).chevron(this);
        Runnable show = () -> row.value(GameSettings.shortName(names[cur.getAsInt()]));
        row.view.setOnClickListener(v -> Ui.choice(this, Tx.s(title), about)
                .setSingleChoiceItems(names, cur.getAsInt(), (d, w) -> { d.dismiss(); set.accept(w); show.run(); refreshSettings(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        show.run();
        return row;
    }

    /** Settings › Appearance › Language: System default first, then each language by its own name (Languages); the system recreates the screens after a pick */
    private Ui.Setting languageRow() {
        Ui.Setting row = new Ui.Setting(this, "🌐", Tx.s(R.string.settings_language_title), null).chevron(this);
        row.value(Languages.current(this));
        row.view.setOnClickListener(v -> {
            String[] names = new String[Languages.LIST.length + 1];
            names[0] = Languages.systemLabel();
            for (int i = 0; i < Languages.LIST.length; i++) names[i + 1] = Languages.LIST[i].label();
            Languages.Lang cur = Languages.picked(this);
            int sel = 0;
            for (int i = 0; i < Languages.LIST.length; i++) if (Languages.LIST[i] == cur) sel = i + 1;
            new PadFocus.Builder(this).setTitle(Tx.s(R.string.settings_language_title))
                    .setSingleChoiceItems(names, sel, (d, w) -> { d.dismiss(); Languages.apply(this, w == 0 ? null : Languages.LIST[w - 1]); })
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        });
        return row;
    }

    /** Every section's page, in the order of the list. All are built at once: the list names their rows, and refreshSettings sets the values of all */
    private java.util.Map<Section, SectionPage> settingsPages() {
        accessCard = null;
        gameBox = null;
        java.util.Map<Section, SectionPage> pages = new java.util.EnumMap<>(Section.class);
        for (Section s : Section.values()) pages.put(s, new SectionPage(this));
        picturePage(pages.get(Section.PICTURE));
        speedPage(pages.get(Section.SPEED));
        controlsPage(pages.get(Section.CONTROLS));
        playingPage(pages.get(Section.PLAYING));
        for (Section s : Section.values())   // (Player 1, the panel's look and the time of day are one for every game)
            if (s.everyGame()) pages.get(s).note(Tx.s(s == Section.PICTURE || s == Section.SPEED ? R.string.settings_each_game_s_page_can : R.string.settings_each_game_s_page_can_most));
        generalPage(pages.get(Section.GENERAL));
        storagePage(pages.get(Section.STORAGE));
        updatesPage(pages.get(Section.UPDATES));
        helpPage(pages.get(Section.HELP));
        advancedPage(pages.get(Section.ADVANCED));
        refreshSettings();
        return pages;
    }

    // The pages of every game's defaults. A row here is on a game's page too (GameSettings), in the tab of the same name, and in the in-game panel, which writes the game's own

    private void picturePage(SectionPage p) {
        resRow = new Ui.Setting(this, "🖼️", Tx.s(R.string.common_resolution), v -> gameRes()).chevron(this);
        if (Profile.anyResolution()) p.add(resRow);   // else no game of this APK has a window_fn or graphics_scale lever: the default would do nothing
        p.add(choiceRow("🔍", R.string.common_upscaler, Tx.s(R.string.settings_help_upscaler), Tx.arr(R.array.arr_upscaler_modes), () -> GameUpscaler.mode(this), w -> GameUpscaler.modeDefault(this, w)));
        sharpRow = p.belongs(choiceRow("✨", R.string.common_fsr_sharpness, null, Tx.arr(R.array.arr_fsr_sharp), () -> GameUpscaler.sharpIndex(GameUpscaler.sharp(this)),
                w -> GameUpscaler.sharpDefault(this, GameUpscaler.SHARPS[w])).sub());
        p.add(choiceRow("📺", R.string.game_screen_fit, Tx.s(R.string.settings_help_screen_fit), Tx.arr(R.array.arr_display), () -> Prefs.stretch(this) ? 1 : 0, w -> Prefs.stretchDefault(this, w == 1)));
        overlayRow = p.add(new Ui.Setting(this, "👀", Tx.s(R.string.settings_overlay), v -> overlayItems())
                .toggle(this, Prefs.overlay(this), (b, on) -> { Prefs.overlay(this, on); refreshSettings(); }));
        p.add(choiceRow("🔲", R.string.common_picture_size, Tx.s(R.string.settings_help_picture_size), GameSettings.sizeNames(), () -> GameSettings.sizeIndex(Prefs.pictureSize(this)),
                w -> Prefs.pictureSizeDefault(this, GameSettings.sizeOfIndex(w))));
        p.add(choiceRow("🔨", R.string.settings_building_shaders_label, Tx.s(R.string.settings_building_shaders_label_note), Overlay.labelChoices(), () -> Prefs.layerLabel(this),
                w -> Prefs.layerLabel(this, w)));   // the small count over a game that builds shaders while it plays
        p.add(choiceRow("🔄", R.string.common_screen_rotation, rotationHelp(), Tx.arr(R.array.arr_rotation), () -> Prefs.rotationAuto(this) ? 1 : 0, w -> Prefs.rotationAuto(this, w == 1)));
    }

    private void speedPage(SectionPage p) {
        capRow = p.add(new Ui.Setting(this, "⏱️", Tx.s(R.string.common_frame_rate_cap), v -> fpsCap()).chevron(this));
        lsfgRow = p.add(new Ui.Setting(this, "✨", Tx.s(R.string.settings_frame_generation), v -> frameGen()).chevron(this));
        drsRow = p.add(new Ui.Setting(this, "📏", Tx.s(R.string.common_dynamic_resolution), v -> DrsSlider.dialog(this, "", Prefs.drs(this), null, true, w -> Prefs.drsDefault(this, w),
                this::refreshSettings)).chevron(this));
        gpuRow = p.add(new Ui.Setting(this, "🎮", Tx.s(R.string.common_gpu_driver), v -> GpuDriver.dialog(this, PICK_DRIVER)).chevron(this));   // custom GPU drivers (GpuDriver.java)
        p.add(new Ui.Setting(this, "🚀", Tx.s(R.string.common_use_fast_cores), null).toggle(this, Prefs.pinThreads(this), (b, on) -> Prefs.pinThreadsDefault(this, on))
                .value(Tx.s(R.string.settings_keeps_the_busiest_threads_off)));
    }

    private void controlsPage(SectionPage p) {
        p.group(R.string.settings_touchscreen);
        p.add(choiceRow("🎮", R.string.common_on_screen_controls, Tx.s(R.string.home_auto_hidden_while_a_controller), Tx.arr(R.array.arr_touch_mode), () -> TouchControls.mode(this), w -> TouchControls.mode(this, w)));
        lookRow = p.add(new Ui.Setting(this, "🎨", Tx.s(R.string.settings_touch_look), v -> touchLook()).chevron(this));
        p.add(new Ui.Setting(this, "🔘", Tx.s(R.string.settings_show_hide_button), null).toggle(this, TouchControls.toggleButton(this), (b, on) -> TouchControls.toggleButton(this, on))
                .value(Tx.s(R.string.settings_the_small_button_at_the)));
        p.group(R.string.game_controllers);
        Ui.Setting padMap = new Ui.Setting(this, "🕹️", Tx.s(R.string.common_button_mapping), null).chevron(this);
        padMap.view.setOnClickListener(v -> PadMapUi.forDefault(this, () -> padMap.value(PadMapUi.label(this, null))));
        p.add(padMap.value(PadMapUi.label(this, null)));
        p.add(choiceRow("🅰️", R.string.settings_xbox_button_label_swap, null, Tx.arr(R.array.arr_xbox), () -> Prefs.xboxButtons(this), w -> Prefs.xboxButtonsDefault(this, w)));
        p.add(new Ui.Setting(this, "📳", Tx.s(R.string.common_rumble), null).toggle(this, Prefs.rumble(this), (b, on) -> Prefs.rumbleDefault(this, on))
                .value(Tx.s(R.string.settings_on_the_controller_or_the)));
        p.add(choiceRow("🎯", R.string.game_motion_sensitivity, Tx.s(R.string.game_how_far_the_phone_s), Prefs.MOTION_NAMES, () -> Prefs.motionSens(this), w -> Prefs.motionSensDefault(this, w)));
        oneRow = p.add(new Ui.Setting(this, "1️⃣", Tx.s(R.string.game_player_1), v -> playerOne()).chevron(this));   // one setting for every game (playerOne)
        p.group(R.string.settings_in_game_panel);
        // How a controller opens the in-game panel (PadPanel); by touch it opens with a swipe in from the right edge or Back
        p.add(choiceRow("🎛️", R.string.game_controller_panel, Tx.s(R.string.settings_help_open_panel), Tx.arr(R.array.arr_pad_open), () -> Prefs.panelPad(this), w -> Prefs.panelPad(this, w)));
        panelRow = p.add(new Ui.Setting(this, "🔠", Tx.s(R.string.settings_panel_look), v -> panelLook()).chevron(this));   // the panel's own look: one setting for every game (panelLook)
    }

    private void playingPage(SectionPage p) {
        Ui.Setting vol = new Ui.Setting(this, "🔊", Tx.s(R.string.common_volume), null).chevron(this);
        vol.view.setOnClickListener(v -> StepSlider.dialog(this, Tx.s(R.string.common_volume), "", AppVolume.names(),
                AppVolume.stepOf(Prefs.volume(this)), AppVolume.label(AppVolume.MIN), AppVolume.label(AppVolume.MAX), null, true,
                i -> {
                    int pct = AppVolume.pctOfStep(i);
                    Prefs.volumeDefault(this, pct);
                    vol.value(AppVolume.label(pct));
                }, () -> {}));
        p.add(vol.value(AppVolume.label(Prefs.volume(this))).note(Tx.s(R.string.settings_volume_note)));
        p.add(new Ui.Setting(this, "⏸️", Tx.s(R.string.game_pause_on_return), null).toggle(this, Prefs.pauseOnReturn(this), (b, on) -> Prefs.pauseOnReturnDefault(this, on))
                .says(Tx.s(R.string.game_back_from_the_background_paused), Tx.s(R.string.game_back_from_the_background_runs)));
        p.add(SecondScreenSetting.row(this, null));
        timeRow = p.add(new Ui.Setting(this, "🕒", Tx.s(R.string.common_time_of_day), v -> TimeOfDay.dialog(this, this::refreshSettings)).chevron(this));   // the clock the next start gives the game (Prefs.timeOverride → DM_TIME)
    }

    // The app's own pages

    private void generalPage(SectionPage p) {
        p.add(languageRow());
        p.add(choiceRow("🌗", R.string.settings_theme, null, Tx.arr(R.array.arr_theme), () -> Prefs.theme(this), w -> { Prefs.theme(this, w); NxApp.applyTheme(this); }));
        Ui.Setting bg = new Ui.Setting(this, "🖼️", Tx.s(R.string.settings_background), null).chevron(this);
        bg.view.setOnClickListener(v -> new PadFocus.Builder(this).setTitle(Tx.s(R.string.settings_background))
                .setSingleChoiceItems(Tx.arr(R.array.arr_background), Prefs.background(this), (d, w) -> {
                    d.dismiss();
                    if (w == 2) {   // a picture: pick it first, the choice is kept once it is read
                        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("image/*");
                        startActivityForResult(i, PICK_BG);
                        return;
                    }
                    Prefs.background(this, w);
                    bananas.setLook(w);
                    bg.value(Tx.arr(R.array.arr_background)[w]);
                }).setNegativeButton(Tx.s(R.string.common_cancel), null).show());
        p.add(bg.value(Tx.arr(R.array.arr_background)[Prefs.background(this)]));
        p.add(new Ui.Setting(this, "🎴", Tx.s(R.string.settings_switch2_home), null).toggle(this, Prefs.switch2Ui(this), (b, on) -> Prefs.switch2Ui(this, on))   // ours (Switch2Home.java)
                .value(Tx.s(R.string.settings_switch2_home_note)));
        p.add(choiceRow("🗂️", R.string.settings_home_layout, null, Tx.arr(R.array.arr_home_layout), () -> HomeLayout.mode(this), w -> Prefs.homeLayout(this, w)));   // Home is built again when Settings closes
        p.add(new Ui.Setting(this, "🔔", Tx.s(R.string.settings_ui_sounds), null).toggle(this, Prefs.uiSounds(this), (b, on) -> { Prefs.uiSounds(this, on); if (on) UiSound.select(this); })
                .value(Tx.s(R.string.settings_a_tick_when_the_focus)));
        Ui.Setting snd = new Ui.Setting(this, "🎵", Tx.s(R.string.settings_my_sound), null).chevron(this);
        snd.view.setOnClickListener(v -> {
            if (UiSound.custom(this).isFile()) new PadFocus.Builder(this).setTitle(Tx.s(R.string.settings_my_sound)).setItems(new String[]{Tx.s(R.string.settings_pick_another_sound), Tx.s(R.string.settings_use_the_built_in_sounds)}, (d, w) -> {
                if (w == 0) pickSound(); else { UiSound.clearCustom(this); snd.value(Tx.s(R.string.settings_sound_built_in)); }
            }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            else pickSound();
        });
        p.add(snd.value(Tx.s(UiSound.custom(this).isFile() ? R.string.settings_your_sound : R.string.settings_sound_built_in)));
        if (!BuildConfig.NX_DEVELOPMENT && ExperimentalGames.available()) p.add(new Ui.Setting(this, "🧪", Tx.s(R.string.experimental_show), null)
                .toggle(this, Prefs.of(this).getBoolean("show_experimental", true),
                        (b, on) -> Prefs.of(this).edit().putBoolean("show_experimental", on).apply()));
        if (BuildConfig.DEBUG) p.add(new Ui.Setting(this, "🧪", Tx.s(R.string.settings_sample_games), null).toggle(this, Prefs.demoGames(this), (b, on) -> { Prefs.demoGames(this, on); refresh(); })
                .value(Tx.s(R.string.settings_test_builds_shows_sample_tiles)));
    }

    private void storagePage(SectionPage p) {
        // One Folders row: the games folders (GamesFolders.java), and from its sheet each game's game, pack and save folders (Folders.dialog), kept across updates
        gamesFoldersRow = p.add(new Ui.Setting(this, "📁", Tx.s(R.string.common_folders), v -> GamesFolders.sheet(this)).value(GamesFolders.summary(this)).chevron(this));
        keysRow = p.add(new Ui.Setting(this, "🔑", Tx.s(R.string.keys_import), v -> NspExtract.keysDialog(this, PICK_PROD_KEYS, PICK_TITLE_KEYS)).chevron(this));   // ours: the user's prod.keys / title.keys for .nsp and .xci (NspExtract)
        p.add(new Ui.Setting(this, "🧹", Tx.s(R.string.settings_free_up_space), v -> StorageUi.dialog(this)).value(Tx.s(R.string.settings_remove_leftovers_and_old_files)).chevron(this));   // (StorageUi.java)
        // some phones stop or slow a background job once the screen is off (GitHub discussion 58): Home keeps the screen on while preparing (Ondevice), the service its wake lock
        p.add(new Ui.Setting(this, "🔆", Tx.s(R.string.settings_keep_the_screen_on_while), null).toggle(this, Prefs.keepScreenPreparing(this), (b, on) -> Prefs.keepScreenPreparing(this, on))
                .value(Tx.s(R.string.settings_while_home_shows_a_game)));
    }

    /** Updater: the release app also checks at every fresh start */
    private void updatesPage(SectionPage p) {
        updateRow = p.add(new Ui.Setting(this, "🔄", Tx.s(R.string.common_check_for_updates), v -> Updater.checkNow(this)).chevron(this));
        channelRow = p.add(Updater.channelSetting(this));   // Update channel: Stable, Hotfix or Preview; names a newer release on another channel
        Updater.seen(this);   // Settings shows the waiting update: the dot goes (a critical one keeps it)
        p.add(new Ui.Setting(this, "💾", Tx.s(R.string.settings_backup_before_update), null)   // UpdateBackupUi: the saves outside app storage before an update installs
                .toggle(this, Prefs.backupBeforeUpdate(this), (b, on) -> Prefs.backupBeforeUpdate(this, on))
                .value(Tx.s(R.string.settings_backup_before_update_note)));
        // a game whose shaders are not this version's is updated in the background at start and at Play (Ondevice.autoUpdate); off: the game's page does it when asked
        p.add(new Ui.Setting(this, "🔨", Tx.s(R.string.settings_update_shaders_automatically), null).toggle(this, Prefs.autoShaderUpdate(this), (b, on) -> Prefs.autoShaderUpdate(this, on))
                .says(Tx.s(R.string.settings_auto_shader_update_on), Tx.s(R.string.settings_auto_shader_update_off)));
        String runLine = Updater.runningBuild(Prefs.updateChannel(this));   // what kind of build this is: a preview or a hotfix says so; a weekly release says nothing
        if (!runLine.isEmpty()) p.note(runLine);
    }

    private void helpPage(SectionPage p) {
        p.add(new Ui.Setting(this, "📖", Tx.s(R.string.settings_player_wiki), v -> openLink(WIKI_URL)).chevron(this)
                .value(Tx.s(R.string.settings_guides_what_every_setting_does)));
        p.add(new Ui.Setting(this, "📋", Tx.s(R.string.common_readiness_check), v -> startActivityForResult(new Intent(this, ReadinessActivity.class), ReadinessActivity.REQUEST))
                .value(Tx.s(R.string.settings_can_this_phone_run_your)).chevron(this));   // (ReadinessActivity.java)
        p.add(new Ui.Setting(this, "📨", Tx.s(R.string.common_share_log), v -> shareLog()).value(Tx.s(R.string.settings_the_newest_log)).chevron(this));
        p.add(new Ui.Setting(this, "🎲", Tx.s(R.string.settings_games_in_app), v -> gamesInApp()).value(String.valueOf(Profile.all().size())).chevron(this));
        LinearLayout about = Ui.add(p.view, Ui.card(this), 12);
        TextView tag = Ui.chip(this, Prefs.buildTag(this));   // which build this is (also the first line of every log)
        Ui.copyOnHold(tag);
        about.addView(tag, Ui.wrap());
        poppedText = Ui.small(this, poppedLine(Prefs.bananasPopped(this)));   // the background's bananas pop when tapped (BananaBackgroundView)
        Ui.add(about, poppedText, 10);
        Ui.add(about, Ui.small(this, Tx.s(R.string.settings_credits) + (BuildConfig.NX_LSFG ? "" : Tx.s(R.string.settings_built_without_lsfg))), 6);
    }

    /** Settings › Help and about › Games in this app: the games this build includes with their title IDs, so a player can tell whether it has theirs (Profile.missing points here) */
    private void gamesInApp() {
        StringBuilder ids = new StringBuilder();
        for (Profile p : Profile.all()) ids.append(ids.length() == 0 ? "" : "\n").append(p.name).append(" (").append(p.titleId).append(")");   // names and title IDs, not text
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        TextView t = Ui.small(this, ids);
        Ui.copyOnHold(t);
        box.addView(t);
        Ui.sheet(this, Tx.s(R.string.settings_games_in_app), box).setPositiveButton(Tx.s(R.string.common_close), null).show();
    }

    /** What a player does not need day to day: the host's switches, the testers' rows, the log over the start, the checks for a bug report */
    private void advancedPage(SectionPage p) {
        Ui.Setting adv = new Ui.Setting(this, "🛠️", Tx.s(R.string.game_advanced_switches), null).chevron(this);   // every switch the host offers, by area, with search (AdvancedPage.java)
        Runnable set = () -> { int n = AdvancedSettings.count(this, null); adv.value(n == 0 ? Tx.s(R.string.common_every_switch_by_area) : Tx.n(R.plurals.common_n_set, n, n)); };
        adv.view.setOnClickListener(v -> AdvancedPage.show(this, null, null, set));
        set.run();
        p.add(adv);
        p.add(new Ui.Setting(this, "🧰", Tx.s(R.string.settings_tester_settings), null).toggle(this, Prefs.testerRows(this), (b, on) -> Prefs.testerRows(this, on))
                .says(Tx.s(R.string.settings_showing_the_rows_made_for), Tx.s(R.string.settings_hidden_a_game_with_resolution)));   // (Prefs.simpleRes)
        p.add(new Ui.Setting(this, "📜", Tx.s(R.string.settings_startup_log), null)
                .toggle(this, Prefs.startupLog(this), (b, on) -> Prefs.startupLog(this, on))
                .value(Tx.s(R.string.settings_startup_log_note)));
        p.add(new Ui.Setting(this, "🧪", Tx.s(R.string.settings_graphics_self_test), v -> startActivity(new Intent(this, SelftestActivity.class))).value(Tx.s(R.string.settings_needs_no_game)).chevron(this));
        if (BuildConfig.NX_PLAY) {   // a test build always takes adb's commands (Prefs.adbControl)
            Ui.Setting adb = new Ui.Setting(this, "🔌", Tx.s(R.string.settings_adb_control_debug), null)
                    .value(Tx.s(R.string.settings_lets_adb_commands_add_games));
            adb.toggle(this, Prefs.adbControl(this), (b, on) -> {
                if (on == Prefs.adbControl(this)) return;   // the switch set back to what is stored (below): nothing to do
                if (!on) { Prefs.adbControl(this, false); return; }
                b.setChecked(false);   // stays off until confirmed
                Ui.confirmDanger(this, Tx.s(R.string.settings_turn_adb_control_on), Tx.s(R.string.settings_adb_control_warning),
                        Tx.s(R.string.settings_turn_on), () -> { Prefs.adbControl(this, true); b.setChecked(true); });
            });
            p.add(adb);
        }
        p.note(Tx.s(R.string.game_for_testing_and_troubleshooting));
    }

    private Ui.Setting gamesFoldersRow;

    /** The settings rows' current values (after a dialog, on resume) */
    void refreshSettings() {
        if (gamesFoldersRow != null) gamesFoldersRow.value(GamesFolders.summary(this));
        if (overlayRow == null) return;
        updateRow.value(Updater.versionText(this));
        if (updatesLine != null) updatesLine.value(Updater.versionText(this));   // the same in the list of sections
        boolean ov = Prefs.overlay(this);
        if (overlayRow.toggle.isChecked() != ov) overlayRow.toggle.setChecked(ov);
        int n = 0;
        for (String[] it : Overlay.ITEMS) if (Prefs.overlayItem(this, it[0])) n++;
        overlayRow.value(ov ? Overlay.simple(this, null) ? Tx.s(R.string.game_overlay_simple_value) : Tx.s(R.string.home_on_n_of_m_items, n, Overlay.ITEMS.length) : Tx.s(R.string.game_off));
        resRow.value(resLabel());
        capRow.value(capLabel(Prefs.fpsCap(this)));
        sharpRow.value(GameUpscaler.sharpName(GameUpscaler.sharp(this)));
        sharpRow.view.setVisibility(GameUpscaler.mode(this) == GameUpscaler.MODE_FSR ? View.VISIBLE : View.GONE);
        drsRow.value(Prefs.DRS_NAMES[Prefs.drs(this)]);
        lsfgRow.value(Lsfg.on(this) ? Lsfg.label(this, null) + (!Lsfg.nativeFg(this, null) && Lsfg.find(this) == null ? Tx.s(R.string.home_lossless_dll_missing) : "") : Tx.s(R.string.game_off));   // Native FG only without LSFG (Lsfg.engine)
        lookRow.value(GameSettings.touchLookValue(this, null));
        panelRow.value(Tx.arr(R.array.arr_panel_look)[Prefs.panelSize(this)] + " · " + Tx.arr(R.array.arr_panel_look)[Prefs.panelText(this)]);
        refreshPlayerLabel();
        GpuDriver.Info d = GpuDriver.selected(this);
        gpuRow.value(d == null ? Tx.s(R.string.common_system) : d.label());
        keysRow.value(NspExtract.keysState(this));
        timeRow.value(TimeOfDay.label(this));
    }

    // A startup check can finish while a dialog owns focus. ReleasePage is a view in this window.
    private UpdateCheck.Update pendingRelease;

    void offerRelease(UpdateCheck.Update update) {
        if (!hasWindowFocus()) {
            pendingRelease = update;
            return;
        }
        pendingRelease = null;
        Updater.popup(this, update);
    }

    @Override public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (focus) {
            refreshSettings();
            if (pendingRelease != null) offerRelease(pendingRelease);
        }
    }

    @Override protected void onNewIntent(Intent i) {
        super.onNewIntent(i);
        if (ProgramSwitch.take(this, i)) return;   // a game of several programs starts its next program (the game's screen sent Home this)
        if (GameReturn.back(this, i)) return;   // the app's icon while a game runs: back to the game, not Home (the icon brought Home's task forward; the game's own task waits behind it)
        fromIntent(i);
    }

    /** adb: am start -n dev.nxnative.android/.MainActivity --es game <game folder> [--es pack <pack folder>] [--es save <save folder>] [--ez run true] adds the game without
     *  the pickers (android/TESTING.md); --es add_game <folder or .nup> takes Add game's own path instead (gamePicked: all of a folder's games added, Prepare asked); save is the save folder Folders would pick for it (test runs of a play or release app keep away from the user's saves/<id>) */
    private void fromIntent(Intent i) {
        i = gated(i);
        if ((settingsPage || settingsGame != null) && (i.hasExtra("game") || i.hasExtra("add_game") || i.hasExtra("ondevice_dump") || i.hasExtra("ondevice_pause"))) page(false);   // these act on Home's cards
        Ondevice.fromIntent(this, i);   // --es ondevice_dump <dump folder> [--ez ondevice_start true] (Ondevice)
        GpuDriver.fromIntent(this, i);   // --es gpu_driver_zip <zip> / --es gpu_driver <name | system>
        if (!BuildConfig.NX_LIVE && i.getBooleanExtra("release_page_sample", false)) Updater.popup(this, ReleasePage.sample(this));   // test builds: --ez release_page_sample true shows the release page with a sample body
        PackUi.fromIntent(this, i);   // test app: --es pack_title <id> --es pack_export <folder> | --es pack_import <zip or folder>
        CacheExport.fromIntent(this, i);   // test app: --es cache_export <title ID> (pipeline cache + shader libraries to Download/nx-export)
        String fg = i.getStringExtra("frontend_game");   // FrontendLaunch: a game it could not start at once
        if (fg != null) { fromFrontend(new File(fg)); return; }
        String ag = i.getStringExtra("add_game");   // Add game's own path for a picked folder or .nup (gamePicked), without the picker
        if (ag != null) { if (!needAccess(new File(ag))) gamePicked(new File(ag)); return; }
        String game = i.getStringExtra("game");
        if (game == null) return;
        File dir = new File(game);   // a game folder or a .nup (NUP.md)
        String id;
        try { id = Pack.playableIdOf(dir); } catch (IOException e) { error(e.getMessage()); return; }   // (a Switch 2 Edition this APK runs beside a game it does not)
        String p = i.getStringExtra("pack");
        File pack = p != null ? new File(p) : Folders.packFor(this, dir, id);
        if (pack == null) { error(Tx.s(R.string.err_no_pack_found_next_to, id, game)); return; }
        String save = i.getStringExtra("save");
        // An adb test run can resolve to an edition whose save belongs to the
        // base application. Carry the folder with the run across that choice.
        boolean isolated = save != null && !BuildConfig.NX_PLAY && i.getBooleanExtra("run", false);
        // A full catalog can offer both programs. An explicit test pack can
        // select the installed edition without changing the saved card.
        if (isolated && p != null) {
            try {
                Pack requested = Pack.read(pack);
                if (!requested.titleId.equals(id) && requested.matchesEdition(id, Edition.program1(dir))) {
                    String problem = addProblem(dir, requested.titleId, pack);
                    if (problem != null) { error(problem); return; }
                    launchGame(new Game(requested.titleId, requested.name, dir.getPath(), pack.getPath()), new File(save).getPath());
                    return;
                }
            } catch (IOException e) { error(e.getMessage()); return; }
        }
        boolean run = i.getBooleanExtra("run", false);
        // A launcher can send the same game and pack on every Play. Keep its existing card and validation.
        boolean listed = false;
        if (run) for (Game g : games) {
            if (g.titleId.equals(id) && GameList.samePath(g.gameDir, dir.getPath()) && GameList.samePath(g.packDir, pack.getPath())) {
                listed = true;
                break;
            }
        }
        if (!listed && !addWithPack(dir, id, pack, null, !run)) return;
        if (save != null && !isolated) Prefs.folder(this, "save_" + id, new File(save).getPath());
        if (run) for (Game g : games) if (g.titleId.equals(id) && GameList.samePath(g.gameDir, dir.getPath())) {
            launch(g, isolated ? new File(save).getPath() : null);
            break;
        }
    }

    /** The intent without its adb control extras (AdbControl) while Prefs.adbControl refuses them: MainActivity is exported, so any app may send them (a toast and a
     *  log line say that some were dropped). Ported from Anka Native 0.2.2 (EddizEge, MIT; its issue #7) */
    private Intent gated(Intent i) {
        if (i == null || Prefs.adbControl(this)) return i;
        List<String> asked = AdbControl.asked(i::hasExtra);
        if (asked.isEmpty()) return i;
        android.util.Log.w("nxnative", "launcher intent from " + getReferrer() + " with " + asked + " ignored: ADB control is off (Settings › Advanced › ADB control)");
        Toast.makeText(this, Tx.s(R.string.home_a_command_from_another_app), Toast.LENGTH_LONG).show();
        Intent out = new Intent(i);
        for (String k : asked) out.removeExtra(k);
        return out;
    }

    /** A game a frontend sent that needs the user (FrontendLaunch.ready): its card's Play says what is missing and offers the fix; a new game takes the steps of a picked one */
    private void fromFrontend(File game) {
        if (!onHome()) page(false);
        refresh();   // FrontendLaunch may have added its card
        if (needAccess(game)) return;
        for (Game g : games) if (GameList.samePath(g.gameDir, game.getPath())) { launch(g); return; }
        gamePicked(game);
    }

    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        GameReturn.homeInRecents(this, true);   // Home's card in Recents again (a game's screen leaves it out while it shows: one card, the game's)
        if (gameBox != null && Game.load(this).size() != games.size()) refresh();   // a card FrontendLaunch added while Home was in the background
        checkChangedFiles();
        onResumeViews();
        Ondevice.resume(this);
        String[] later = NspExtract.takeLater(this);   // ours: an import that ended while the app was closed goes on now
        if (later[1] != null) error(later[1]);
        else if (later[0] != null) imported(new File(later[0]));
        Updater.resume(this);   // back from "Install unknown apps" with an update download waiting
        ExitWatch.resume(this);
        sampleTick();   // the shader check's cards (the line goes on by itself in the background)
        updateTick();   // a game that ended unexpectedly: "The game stopped unexpectedly", once (and every 2 s while a game runs and Home shows)
    }

    private void onResumeViews() {
        if (accessCard != null) accessCard.setVisibility(Environment.isExternalStorageManager() || !listNeedsAccess() ? View.GONE : View.VISIBLE);
        topFocus();   // Down from the top row goes to the card while it shows
        bananas.setRunning(!onHome() || !Prefs.switch2Ui(this));
        refreshSettings();
        workTick();
    }

    @Override protected void onStop() {
        Ondevice.stopped(this);
        super.onStop();
    }

    /** The bananas stop while the screen is covered (a game, the self-test, settings) or off */
    @Override protected void onPause() {
        resumed = false;
        ++pickerRequest; ++labelRequest;
        UsersUi.commitName(this);
        bananas.setRunning(false);
        Ondevice.pause(this);
        ExitWatch.pause();
        updateUi.removeCallbacks(updateRun);
        super.onPause();
    }

    // ---- A game card whose shaders are updated in the background (Ondevice.autoUpdate) while it stays playable: its state line carries the update's count and time left,
    // every 2 s while Home shows ("Updating shaders 1,234 / 22,852 · about 12 min left"); when the job is done the cards are checked again ----
    private final java.util.Map<TextView, Game> updating = new java.util.HashMap<>();
    private final android.os.Handler updateUi = new android.os.Handler(android.os.Looper.getMainLooper());
    private final Runnable updateRun = this::updateTick;
    private String updateDone;
    // ---- The quick shader check (Ondevice.sampledKeep, SampleQueue): on Home its pack's tile shows the corner ring with the check's progress (updateTick; its words are the ring's
    // description), on the game's page a card with the bar and Skip (GameSettings.shaderCheckCard). When the line changes the tiles stay: their words follow (updateTick), and a
    // game whose check ended is checked again on its tile. Home's own checks put the games into the line, so building it again would start all of them over ----
    private final java.util.Set<TextView> sampleSeen = new java.util.HashSet<>();   // tiles that showed the quick check of the shaders
    private String sampleSig = "";
    private final Runnable sampleRun = this::sampleTick;

    private void sampleTick() {
        updateUi.removeCallbacks(sampleRun);
        if (!resumed) return;
        if (!Ondevice.sampleSignature().equals(sampleSig)) {   // a check started, ended, was skipped, or the line moved
            if (gameBox == null) { for (Game g : updating.values()) invalidateGame(g.titleId); refresh(); return; }   // Home is away: it is built again when it comes back
            sampleSig = Ondevice.sampleSignature();
            updateTick();
        }
        if (Ondevice.sampleAny()) updateUi.postDelayed(sampleRun, 2000);
    }

    private void updateTick() {
        updateUi.removeCallbacks(updateRun);
        if (!resumed || updating.isEmpty()) return;
        boolean done = false;
        List<TextView> ended = new ArrayList<>();   // tiles whose quick check of the shaders ended
        for (java.util.Map.Entry<TextView, Game> e : updating.entrySet()) {
            if (e.getKey().getParent() == null) continue;   // a card of an older list
            Game g = e.getValue();
            shaderProgress.remove(e.getKey());
            Job j = Ondevice.cardJob(this, g);
            if (j == null && Ondevice.sampling(new File(g.packDir))) {   // the quick check: its words and its bar on the tile's ring
                Ondevice.SampleView sv = Ondevice.sampleView(new File(g.packDir));
                state(e.getKey(), sv == null ? PrepareText.CHECKING_SHADERS() : sv.text, R.color.bn_leaf, ST_SOFT | ST_WORKING);
                if (sv != null && sv.bar > 0) shaderProgress.put(e.getKey(), sv.bar / 1000f);
                sampleSeen.add(e.getKey());
                continue;
            }
            if (j == null && sampleSeen.remove(e.getKey())) {   // the quick check ended: kept (the library is this version's: the card is checked again, "Ready") or not (the update goes on as before)
                if (Pack.libraryOf(new File(g.packDir)) != null) Toast.makeText(this, PrepareText.SHADERS_UP_TO_DATE(), Toast.LENGTH_SHORT).show();
                ended.add(e.getKey());
                continue;
            }
            if (j == null) {   // no update runs for this card: say why instead of "updating" with no count
                String why = Ondevice.busy(this) ? Tx.s(R.string.home_ready_shader_update_waits)
                        : !Pack.deltaAutomatic(new File(g.packDir), g.titleId) ? Tx.s(R.string.home_ready_update) : Tx.s(R.string.home_ready_shader_update_starting);
                state(e.getKey(), why, R.color.bn_leaf, ST_SOFT);
                continue;
            }
            String s = j.state();
            long shTotal = j.shadersTotal();
            if (shTotal > 0) shaderProgress.put(e.getKey(), (float) j.shadersDone() / shTotal); else shaderProgress.remove(e.getKey());
            if (s.equals("done")) {   // once per finished job: a card that still reads as updating after the check is not checked again and again
                String key = j.file.getPath() + ":" + j.file.lastModified();
                if (!key.equals(updateDone)) { updateDone = key; invalidateGame(g.titleId); done = true; }
                continue;
            }
            if (j.currentStep().equals("rewrite")) { state(e.getKey(), s.equals("running") ? Tx.s(R.string.home_ready_updating_game_code) : Tx.s(R.string.home_ready_game_code_update_paused), R.color.bn_leaf, s.equals("running") ? ST_SOFT | ST_WORKING : ST_SOFT); continue; }   // (its progress once the rewrite step reports one)
            state(e.getKey(), ShaderLibs.updatingText(java.util.Locale.getDefault(), j.shadersDone(), j.shadersTotal(), Job.etaText(j.shadersEta()), !s.equals("running")), R.color.bn_leaf, s.equals("running") ? ST_SOFT | ST_WORKING : ST_SOFT);
        }
        if (done) { refresh(); return; }   // the new library is in: the cards' states are checked again ("Ready")
        for (TextView st : ended) {
            updating.remove(st);
            TileInfo ti = tileOf(st);
            if (ti != null && ti.recheck != null) ti.recheck.run();
        }
        updateUi.postDelayed(updateRun, 2000);
    }

    /** The tile whose state st is (artTile: the state is in the tile's hidden column), null: none */
    private static TileInfo tileOf(TextView st) {
        for (android.view.ViewParent p = st.getParent(); p instanceof View; p = p.getParent()) if (((View) p).getTag() instanceof TileInfo) return (TileInfo) ((View) p).getTag();
        return null;
    }

    private static boolean inside(View v, View box) {
        for (Object p = v; p instanceof View; p = ((View) p).getParent()) if (p == box) return box != null;
        return false;
    }

    private void pickSound() {
        startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("audio/*"), PICK_SND);
    }

    private int dp(int v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    /** Home's games: one artwork tile per game in a row that scrolls sideways (also a progress tile while a game is being prepared); with none, a single welcome */
    void refresh() {
        if (isDestroyed()) return;   // a late callback of an activity made again (a fold, the dark mode): the queues of the checks are shared, and it would drop the new Home's
        updating.clear();
        sampleSeen.clear();
        checksRestart();
        sampleSig = Ondevice.sampleSignature();
        updateUi.removeCallbacks(sampleRun);
        if (Ondevice.sampleAny()) updateUi.postDelayed(sampleRun, 2000);
        games.clear();
        games.addAll(Game.load(this));
        java.util.Set<String> paths = new java.util.HashSet<>();
        for (Game g : games) paths.add(g.gameDir);
        homeChecks.retain(paths);
        orderRecent();
        if (Prefs.switch2Ui(this) && onHome()) { Switch2Home.refresh(this); return; }
        if (gameBox == null) { homeStale = true; return; }
        if (BuildConfig.DEBUG && Prefs.demoGames(this)) { refreshDemo(); return; }   // test builds only: sample tiles to judge the look
        if (!merged && games.size() > 1) {   // a list an older version left with two entries of one game: one card each (GameList.collapse; reads the dumps: off the main thread)
            merged = true;
            new Thread(() -> { if (Game.collapse(this)) runOnUiThread(() -> { if (!isFinishing()) refresh(); }); }, "nx-list-merge").start();
        }
        // Built again under the player (a job started, a cover changed): the same game stays selected, and a controller that was on the tiles or the buttons under them stays on
        // it. Read before the views go: Android then gives the focus to the first button of the top row
        View focus = getCurrentFocus();
        boolean onTiles = inside(focus, gameBox) || inside(focus, about), asked = keepSelected != null;
        if (!asked && selected() != null && selected().game != null) keepSelected = selected().game.orderId();
        gameBox.removeAllViews();
        selectedTile = null;
        aboutUpdate();
        if (addFab != null) addFab.setVisibility(View.VISIBLE);   // Add game is always there: with no game it is the only way in (#381: it was hidden and the welcome card had no button)
        List<Game> visible = shownGames();
        // Hidden cards have no tile to request metadata. A switched edition may make one visible.
        if (visible.size() < games.size()) for (Game g : games) {
            if (!visible.contains(g) && Edition.on(this, g.titleId))
                GameMeta.load(this, g, ignored -> {}, id -> editionResolved(g, id));
        }
        boolean empty = visible.isEmpty() && !Ondevice.showing();
        if (sortButton != null) {   // two games need no order to pick
            String how = sortNames()[Prefs.homeSort(this)];
            sortButton.setText(how);
            sortButton.setCompoundDrawablesRelativeWithIntrinsicBounds(null, null, Ui.icon(this, R.drawable.ic_down, R.color.bn_text_2), null);
            sortButton.setContentDescription(Tx.s(R.string.home_sort) + ": " + how);
            sortButton.setVisibility(visible.size() < 3 || moveId != null ? View.GONE : View.VISIBLE);
        }
        topFocus();
        if (addFab != null) addFab.setFocusedByDefault(empty);   // where a controller's first press lands (startSelection): Add game only when there is no game
        if (empty) {   // no game: one line, the button has the focus
            gameBox.addView(emptyHint(), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
            noFocusTint(gameBox);
            boolean first = !tilesShown;
            tilesShown = true;
            if (addFab != null) addFab.post(() -> { if (addFab.isAttachedToWindow() && !addFab.isInTouchMode() && (first || onTiles || getCurrentFocus() == null)) addFab.requestFocus(); });
            aboutUpdate();
            hintUpdate();
            return;
        }
        // One tile per game: while a game is being prepared its tile carries the ring (workTile) and a tap opens the job's sheet (Ondevice.sheet); a game not listed yet gets its tile first
        workTiles.clear();
        ViewGroup row = homeBox();
        boolean prep = Ondevice.showing(), placed = false;
        if (prep) for (Game g : visible) placed |= Ondevice.shows(g);
        if (prep && !placed) { View t = prepTile(); addTile(row, t); workTile(t); }   // a game not listed yet: its tile first
        View keep = null;
        for (Game g : visible) {
            View t = gameCard(g);
            addTile(row, t);
            if (prep && Ondevice.shows(g)) workTile(t);
            if (g.orderId().equals(keepSelected)) keep = layoutNow == HomeLayout.ROW ? t : (View) t.getParent();   // the grid's and the list's item holds the tile
        }
        android.util.Log.i("nxnative", "Home: " + visible.size() + " visible, " + checks.size() + " pending checks");
        startSelection(row, onTiles);
        if (keep != null) {   // the selection stays on the game (a move: the moved one) and the row scrolls to it (once the tiles are laid out)
            final View moved = keep;
            if (!moved.isInTouchMode() && (asked || onTiles || inside(getCurrentFocus(), gameBox))) moved.requestFocus();   // a controller on the top row stays there
            selectTile(moved, false);
            gameBox.postDelayed(() -> { if (moved.isAttachedToWindow() && selectedTile == moved) selectTile(moved, true); }, 250);
        }
        keepSelected = null;
        if (moveId != null && keep != null) { keep.setTranslationY(-dp(10)); keep.setScaleX(1.06f); keep.setScaleY(1.06f); keep.setTranslationZ(dp(12)); }   // the lifted game
        hintUpdate();
    }

    // ---- Reorder games: a long press (or Y on a controller) on a tile opens Move left / Move right; the order is kept as game ids (GameOrder, Prefs.gameOrder) ----
    private String keepSelected;

    /** Home's games in the player's order; a game not in it goes last */
    private List<Game> orderedGames() {
        int how = Prefs.homeSort(this);
        if (how == Prefs.SORT_OWN) return GameOrder.sort(games, Prefs.gameOrderOwn(this), Game::orderId);
        if (how == Prefs.SORT_NAME) {
            java.text.Collator c = java.text.Collator.getInstance();
            List<Game> out = new ArrayList<>(games);
            out.sort((a, b) -> c.compare(a.name, b.name));
            return out;
        }
        return recentGames();
    }

    /** The games played or added last first (kept up to date whatever order Home shows) */
    private List<Game> recentGames() { return GameOrder.sort(games, Prefs.gameOrder(this), Game::orderId); }

    /** The names of Prefs.homeSort's orders */
    private static String[] sortNames() { return new String[] {Tx.s(R.string.home_sort_recent), Tx.s(R.string.home_sort_name), Tx.s(R.string.home_sort_own)}; }

    /** Home's order; Custom says under its name how it is made. It starts as what Home shows now, unless the player made one before; Move switches to it too (startMove) */
    private void askSort() {
        String[] names = sortNames();
        String own = names[Prefs.SORT_OWN];
        android.text.SpannableString two = new android.text.SpannableString(own + "\n" + Tx.s(R.string.home_sort_own_hint, Tx.s(R.string.home_move_game)));
        two.setSpan(new android.text.style.RelativeSizeSpan(0.75f), own.length(), two.length(), 0);
        two.setSpan(new android.text.style.ForegroundColorSpan(Ui.col(this, R.color.bn_text_2)), own.length(), two.length(), 0);
        CharSequence[] rows = new CharSequence[names.length];   // not the String[] itself: it cannot hold the two-line one
        System.arraycopy(names, 0, rows, 0, names.length);
        rows[Prefs.SORT_OWN] = two;
        new PadFocus.Builder(this).setTitle(Tx.s(R.string.home_sort)).setSingleChoiceItems(rows, Prefs.homeSort(this), (d, w) -> {
            d.dismiss();
            if (w == Prefs.SORT_OWN && Prefs.gameOrderOwn(this).isEmpty()) Prefs.gameOrderOwn(this, GameOrder.write(orderedIds()));
            Prefs.homeSort(this, w);
            selectedTile = null;   // a new order starts at its first game
            refresh();
        }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private List<String> orderedIds() {
        List<String> ids = new ArrayList<>();
        for (Game x : orderedGames()) ids.add(x.orderId());
        return ids;
    }

    // Never open a game archive to lay out Home. The icon worker resolves the edition for us.
    private final java.util.Map<String, String> homeEditions = new java.util.HashMap<>();

    private boolean experimentalCard(Game g) {
        String id = Edition.on(this, g.titleId) ? homeEditions.get(g.gameDir) : null;
        return ExperimentalGames.contains(id != null ? id : g.titleId);
    }

    private void editionResolved(Game g, String id) {
        if (isFinishing() || isDestroyed() || !games.contains(g) || !Edition.on(this, g.titleId)) return;
        boolean before = experimentalCard(g);
        homeEditions.put(g.gameDir, id);
        if (before != ExperimentalGames.contains(id)) refresh();
    }

    private List<Game> shownGames() {
        List<Game> ordered = orderedGames();
        if (!BuildConfig.NX_DEVELOPMENT && ExperimentalGames.available() && !Prefs.of(this).getBoolean("show_experimental", true))
            ordered.removeIf(this::experimentalCard);
        return ordered;
    }

    /**
     * Home is a recency list (GameOrder.recent, .front): a game played (start) or added goes first, newest first. The games already on Home keep their places:
     * the first time (Prefs.orderRecent), the order Home shows is stored as it is (the player's order, else the order the games were added in), so nothing moves
     */
    private void orderRecent() {
        List<String> ids = new ArrayList<>();
        for (Game g : games) ids.add(g.orderId());
        if (ids.isEmpty()) return;
        if (!Prefs.orderRecent(this)) {
            List<String> shown = new ArrayList<>();
            for (Game g : recentGames()) shown.add(g.orderId());
            Prefs.gameOrder(this, GameOrder.write(shown));
            Prefs.orderRecent(this, true);
            return;
        }
        List<String> now = GameOrder.recent(Prefs.gameOrder(this), ids);
        if (now != null) Prefs.gameOrder(this, now);
    }

    /**
     * A game's options, from a long press on its tile (Hold X or Y on a controller): Move (a reorder mode, below), Set cover image (and Reset cover when it has one: CoverUi)
     * and Remove game (GameDelete). A tile being prepared keeps its job sheet on a long press (workTile)
     */
    private void optionsMenu(Game g) {
        if (moveId != null) return;
        List<String> labels = new ArrayList<>();
        List<Runnable> acts = new ArrayList<>();
        if (shownGames().size() > 1) { labels.add(Tx.s(R.string.home_move_game)); acts.add(() -> startMove(g)); }
        labels.add(Tx.s(R.string.game_cover_set)); acts.add(() -> CoverUi.start(this, g));
        if (CoverUi.has(this, g)) { labels.add(Tx.s(R.string.game_cover_reset)); acts.add(() -> CoverUi.reset(this, g)); }
        labels.add(Tx.s(R.string.home_rename_game)); acts.add(() -> renameGame(g));
        if (Game.renamed(this, g)) { labels.add(Tx.s(R.string.home_reset_name)); acts.add(() -> { Game.rename(this, g, ""); refresh(); }); }
        labels.add(Tx.s(R.string.home_delete_game_menu)); acts.add(() -> GameDelete.ask(this, g));
        new PadFocus.Builder(this).setTitle(g.name).setItems(labels.toArray(new String[0]), (d, w) -> acts.get(w).run()).show();
    }

    /** Rename game: a text box with the game's name; Save keeps what was typed (Game.rename), an empty box gives the game's own name back */
    private void renameGame(Game g) {
        android.widget.EditText t = new android.widget.EditText(this);
        t.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_FLAG_CAP_WORDS);
        t.setSingleLine(true);
        t.setText(g.name);
        t.setSelection(t.getText().length());
        new PadFocus.Builder(this).setTitle(Tx.s(R.string.home_rename_game)).setView(t)
                .setPositiveButton(Tx.s(R.string.game_save), (x, w) -> { Game.rename(this, g, t.getText().toString()); refresh(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    // ---- Move: a reorder mode. The game is lifted; D-pad (the grid: all four directions) or a tap on another game's place moves it, A or a tap on it puts it down, B cancels ----
    private String moveId;
    private List<String> moveOrig;   // the player's own order and Home's sorting before the move, for a cancel
    private int moveSort;

    private void startMove(Game g) {
        moveId = g.orderId();
        moveOrig = Prefs.gameOrderOwn(this);
        moveSort = Prefs.homeSort(this);
        Prefs.gameOrderOwn(this, GameOrder.write(orderedIds()));   // what Home shows becomes the player's own order, which playing a game does not change
        Prefs.homeSort(this, Prefs.SORT_OWN);
        keepSelected = moveId;
        refresh();
        hintUpdate();
    }

    /** Moves the lifted game by delta places (clamped at the ends) */
    private void stepMove(int delta) {
        List<String> ids = new ArrayList<>();
        for (Game x : shownGames()) ids.add(x.orderId());
        List<String> now = GameOrder.move(ids, moveId, delta);
        if (now.equals(ids)) return;
        // Keep filtered cards in their slots when moving a visible game.
        List<String> all = new ArrayList<>();
        for (Game x : orderedGames()) all.add(x.orderId());
        Prefs.gameOrderOwn(this, GameOrder.withVisibleOrder(all, now));
        keepSelected = moveId;
        refresh();
    }

    private void endMove(boolean keep) {
        if (moveId == null) return;
        if (!keep) { Prefs.gameOrderOwn(this, moveOrig); Prefs.homeSort(this, moveSort); }
        keepSelected = moveId;
        moveId = null;
        moveOrig = null;
        refresh();
        hintUpdate();
    }

    /** A tap in move mode: on the lifted game puts it down, on another moves the lifted one to that place */
    private void tapMove(Game g) {
        if (g.orderId().equals(moveId)) { endMove(true); return; }
        List<Game> shown = shownGames();
        int from = -1, to = -1;
        for (int k = 0; k < shown.size(); k++) { if (shown.get(k).orderId().equals(moveId)) from = k; if (shown.get(k).orderId().equals(g.orderId())) to = k; }
        if (from >= 0 && to >= 0) stepMove(to - from);
    }

    /** A key while a game is lifted: true when it was used (the others are swallowed so nothing else on Home moves) */
    private boolean moveKey(KeyEvent e) {
        int k = e.getKeyCode();
        boolean down = e.getAction() == KeyEvent.ACTION_DOWN;
        if (PadFocus.isBack(k) || k == KeyEvent.KEYCODE_BACK) { if (!down) endMove(false); return true; }
        if (k == KeyEvent.KEYCODE_BUTTON_A || k == KeyEvent.KEYCODE_DPAD_CENTER || k == KeyEvent.KEYCODE_ENTER) { if (down && e.getRepeatCount() == 0) endMove(true); return true; }
        boolean rtl = layoutNow == HomeLayout.ROW && getResources().getConfiguration().getLayoutDirection() == View.LAYOUT_DIRECTION_RTL;
        int cols = layoutNow == HomeLayout.GRID ? HomeLayout.columns(gameBox) : 1;
        int d = 0;
        if (k == KeyEvent.KEYCODE_DPAD_LEFT) d = rtl ? 1 : -1;
        else if (k == KeyEvent.KEYCODE_DPAD_RIGHT) d = rtl ? -1 : 1;
        else if (k == KeyEvent.KEYCODE_DPAD_UP) d = layoutNow == HomeLayout.GRID ? -cols : layoutNow == HomeLayout.LIST ? -1 : 0;
        else if (k == KeyEvent.KEYCODE_DPAD_DOWN) d = layoutNow == HomeLayout.GRID ? cols : layoutNow == HomeLayout.LIST ? 1 : 0;
        else return false;
        if (down && d != 0) stepMove(d);
        return true;
    }

    // ---- The hint bar: the buttons that work now (HintBar), at the bottom of every page ----
    private HintBar hint;

    void hintUpdate() {
        if (hint == null) return;
        boolean pad = HintBar.hasPad(this);
        if (moveId != null) {
            if (pad) hint.set(new String[] {"\u2194", Tx.s(R.string.hint_move)}, new String[] {"A", Tx.s(R.string.hint_place)}, new String[] {"B", Tx.s(R.string.hint_cancel)});
            else hint.set(new String[] {null, Tx.s(R.string.hint_tap_move)});
        } else if (onHome()) {
            View f = getCurrentFocus();
            boolean onTile = f != null && f.getTag() instanceof TileInfo;
            if (games.isEmpty()) { if (pad) hint.set(new String[] {"A", Tx.s(R.string.home_add_game)}); else hint.set(); }
            else if (pad && onTile && layoutNow == HomeLayout.ROW) hint.set(new String[] {"A", Tx.s(R.string.common_play)}, new String[] {"Y", Tx.s(R.string.home_options)}, new String[] {"X", Tx.s(R.string.hint_more_hold)});
            else if (pad && onTile) hint.set(new String[] {"A", Tx.s(R.string.hint_open)}, new String[] {"X", Tx.s(R.string.hint_more_hold)});
            else hint.set();
        } else if (pad) hint.set(new String[] {"A", Tx.s(R.string.hint_select)}, new String[] {"B", Tx.s(R.string.hint_back)});
        else hint.set();
    }

    // ---- A game being prepared: its tile dims and shows a ring with the job's progress and a line on the step, as an install on an icon; a tap opens the job's sheet ----
    private final java.util.List<TileInfo> workTiles = new java.util.ArrayList<>();
    private final android.os.Handler workUi = new android.os.Handler(android.os.Looper.getMainLooper());
    private final Runnable workRun = this::workTick;

    /** The tile of a game that is not listed yet, made from the job (its name, its picture from the .nup when it has one) */
    private View prepTile() {
        TextView st = Ui.status(this, "", R.color.bn_text_2);
        st.setTag(ST_HIDDEN);
        FrameLayout c = artTile(Ondevice.jobName(), st, new LinearLayout(this), v -> Ondevice.sheet(this));
        TextView tile = (TextView) c.getChildAt(0);
        File dump = Ondevice.jobDump();
        if (dump != null) GameMeta.load(dump, m -> { if (m.icon != null) Ui.tileIcon(tile, m.icon); });
        return c;
    }

    private void workTile(View c) {
        TileInfo ti = (TileInfo) c.getTag();
        ti.work = true;
        View.OnClickListener sheet = v -> Ondevice.sheet(this);
        c.setOnClickListener(sheet);
        c.setOnLongClickListener(v -> { sheet.onClick(v); return true; });
        ti.ov.setBackground(Ui.round(0xB3000000, dp(22), 0, 0));
        ti.ov.setVisibility(View.VISIBLE);
        ti.ring.setVisibility(View.VISIBLE);
        ti.badge.setVisibility(View.GONE);
        ti.mark.setVisibility(View.GONE);
        workTiles.add(ti);
        workTick();
    }

    private void workTick() {
        workUi.removeCallbacks(workRun);
        if (!resumed || workTiles.isEmpty()) return;
        boolean demo = BuildConfig.DEBUG && Prefs.demoGames(this);   // the sample tiles: a made-up progress
        float p = demo ? (System.currentTimeMillis() / 150 % 100) / 100f : Ondevice.progress();
        String line = demo ? Tx.s(R.string.common_preparing) : Ondevice.progressLine();
        int state = demo ? Ondevice.TILE_RUNNING : Ondevice.tileState();
        int detail = line.indexOf(": ");   // the tile names the stage only; its detail (the files, the counts) is in the job's sheet and the log
        if (detail > 0) line = line.substring(0, detail);
        for (TileInfo ti : workTiles) {   // the job's state on the ring: running (the arc), waiting (it goes round), paused (the arc stays, II), failed (full, red, !), done
            ti.ring.set(state == Ondevice.TILE_QUEUED ? -1f : state == Ondevice.TILE_FAILED || state == Ondevice.TILE_DONE ? 1f : p);
            ti.ring.look(state == Ondevice.TILE_FAILED ? Ui.col(this, R.color.bn_danger) : state == Ondevice.TILE_PAUSED ? 0xFFFFFFFF : ti.ring.baseColor(),
                    state == Ondevice.TILE_FAILED ? "!" : state == Ondevice.TILE_PAUSED ? "II" : null);
            ti.workLine = line;
            HomeLayout.caption(ti);
            ti.ring.setContentDescription(line);
            if (selected() == ti) aboutUpdate();
        }
        workUi.postDelayed(workRun, 700);
    }

    /** Whether Home's tiles were built once since the screen was made (startSelection) */
    private boolean tilesShown;

    /**
     * A controller or keyboard starts on the first game's tile; the first game is the selected one either way. The app opens in touch mode, where a tile takes no
     * focus (requestFocus does nothing), and a controller's first press leaves it: Android then gives the focus to the window's default view
     * (ViewRootImpl.leaveTouchMode → restoreDefaultFocus), which without one is the first focusable view in the tree, a top-bar button. So the first tile is the
     * window's default focus (setFocusedByDefault; Add game is when there is no game: refresh). Out of touch mode, the first build since the screen was made (the
     * app opened) moves the focus to the first game even when the window already gave it to another view; a later build only when nothing has the focus
     */
    private void startSelection(ViewGroup row, boolean focus) {
        boolean first = !tilesShown || focus;
        tilesShown = true;
        if (gameBox != null) noFocusTint(gameBox);   // the tiles were made after the page was
        for (int k = 0; k < row.getChildCount(); k++)
            if (row.getChildAt(k).getTag() instanceof TileInfo) {
                View t = row.getChildAt(k);
                selectTile(t, false);
                t.setFocusedByDefault(true);
                if (!t.isInTouchMode() && (first || getCurrentFocus() == null)) {
                    if (t.isAttachedToWindow()) t.requestFocus();
                    else t.post(() -> { if (!t.isInTouchMode() && (first || getCurrentFocus() == null)) t.requestFocus(); });   // the app opening: once the page is in the window
                }
                return;
            }
    }

    /** Home's row: a sideways scroll over a line of tiles, in gameBox; returns the line. The tiles are squares as high as the row leaves room for (the selected one grows) */
    private LinearLayout tileRow() {
        android.widget.HorizontalScrollView hs = new android.widget.HorizontalScrollView(this);
        hs.setHorizontalScrollBarEnabled(false);
        hs.setClipToPadding(false);
        hs.setClipChildren(false);
        hs.setOnTouchListener(popListener(hs));   // a tap on the empty part of the row pops a banana
        hs.setHorizontalFadingEdgeEnabled(true);   // a soft edge where more tiles are off screen
        hs.setFadingEdgeLength(dp(40));
        hs.setOverScrollMode(View.OVER_SCROLL_NEVER);
        // A tall window (a phone upright): one big tile in the middle, the next peeking in, the row centred in the space above the bottom bar (no text under the tiles; the tile's content description carries the name), and a swipe settles on a tile
        boolean tall = getResources().getConfiguration().screenWidthDp < 600 && getResources().getConfiguration().orientation == android.content.res.Configuration.ORIENTATION_PORTRAIT;
        final int tallSide = dp(Math.round(getResources().getConfiguration().screenWidthDp * 0.56f));
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setClipChildren(false);
        row.setClipToPadding(false);
        int edge = tall ? (getResources().getDisplayMetrics().widthPixels - tallSide) / 2 : dp(14);
        row.setPadding(tall ? Math.min(dp(14), edge) : dp(14), 0, edge, 0);
        hs.addView(row, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.MATCH_PARENT));
        if (tall) {
            gameBox.setGravity(Gravity.CENTER_VERTICAL);
            gameBox.addView(hs, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Math.round(tallSide * 1.3f)));
            final Runnable[] snap = new Runnable[1];
            snap[0] = () -> {   // the tile nearest the middle is the selected one, and the row settles on it
                int mid = hs.getScrollX() + hs.getWidth() / 2, best = Integer.MAX_VALUE, to = hs.getScrollX();
                View pick = null;
                for (int k = 0; k < row.getChildCount(); k++) {
                    View c = row.getChildAt(k);
                    if (!(c.getTag() instanceof TileInfo)) continue;
                    int cc = c.getLeft() + c.getWidth() / 2, d = Math.abs(cc - mid);
                    if (d < best) { best = d; pick = c; to = cc - hs.getWidth() / 2; }
                }
                if (pick == null) return;
                selectTile(pick, false);
                if (Math.abs(to - hs.getScrollX()) > dp(2)) hs.smoothScrollTo(Math.max(0, to), 0);
            };
            hs.setOnScrollChangeListener((v, x, y, ox, oy) -> { hs.removeCallbacks(snap[0]); hs.postDelayed(snap[0], 140); });
        } else gameBox.addView(hs, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        row.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {   // right to left: the first tile is at the right end, where the row starts
            if (!tall && r - l != or - ol && row.getLayoutDirection() == View.LAYOUT_DIRECTION_RTL) hs.post(() -> hs.scrollTo(Math.max(0, row.getWidth() - hs.getWidth()), 0));
        });
        hs.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
            int h = b - t, side = tall ? tallSide : Math.min(dp(210), Math.round(h * 0.82f));   // room above and below for the selected tile's growth
            for (int k = 0; k < row.getChildCount(); k++) {
                View c = row.getChildAt(k);
                if (!(c.getTag() instanceof TileInfo)) continue;
                ViewGroup.LayoutParams p = c.getLayoutParams();
                if (p.width != side || p.height != side) { p.width = side; p.height = side; c.setLayoutParams(p); }
            }
            int pad = tall ? Math.max(dp(14), (r - l - side) / 2)   // room at both ends so the first and the last tile can stand in the middle
                    : dp(6) + Math.round(side * 0.07f);   // the row starts at the page's edge, with room for the first tile's growth
            if (row.getPaddingLeft() != pad || row.getPaddingRight() != pad) row.setPadding(pad, 0, pad, 0);
        });
        return row;
    }

    private int layoutNow = HomeLayout.ROW;   // the layout Home was built in (Prefs.homeLayout, read at each refresh)

    /** The box Home's tiles go into, for the chosen layout: the sideways row, or the grid or the list (HomeLayout) */
    private ViewGroup homeBox() {
        layoutNow = HomeLayout.mode(this);
        return layoutNow == HomeLayout.ROW ? tileRow() : HomeLayout.container(this, gameBox, layoutNow);
    }

    private void addTile(ViewGroup row, View v) {
        if (layoutNow != HomeLayout.ROW) { HomeLayout.add(this, row, layoutNow, (FrameLayout) v); return; }
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(dp(150), dp(150));
        if (row.getChildCount() > 0) lp.setMarginStart(dp(24));
        row.addView(v, lp);
    }

    /**
     * A game's artwork tile: its picture (or its letter on a colour) over the whole tile, rounded, no text. The name and state are in the dock's label (TileInfo);
     * a tap opens the game's page (GameSettings: settings, saves, storage, Play in its header), as does a long press. The view that gets the state (st) is kept
     * out of sight, with the "Why?" badge the check adds: Home shows neither
     */
    private FrameLayout artTile(String name, TextView st, LinearLayout meta, View.OnClickListener open) {
        FrameLayout c = new FrameLayout(this);
        TextView tile = Ui.tile(this, name, 64);
        tile.setTextSize(48);
        c.addView(tile, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        LinearLayout ov = new LinearLayout(this);   // the state over the picture (overlay)
        ov.setOrientation(LinearLayout.VERTICAL);
        ov.setGravity(Gravity.CENTER);
        ov.setVisibility(View.GONE);
        ProgressRing ring = new ProgressRing(this, Ui.col(this, R.color.bn_banana), true);   // while the game is being prepared: its progress on the dimmed picture, as an install on an icon
        ring.setVisibility(View.GONE);
        ov.addView(ring, new LinearLayout.LayoutParams(dp(64), dp(64)));
        c.addView(ov, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        ProgressRing badge = new ProgressRing(this, Ui.col(this, R.color.bn_banana), false);   // a game that stays playable while something is checked or updated: a small ring in the corner
        badge.setBackground(Ui.round(0x99000000, dp(999), 0, 0));
        badge.setPadding(dp(4), dp(4), dp(4), dp(4));
        badge.setVisibility(View.GONE);
        FrameLayout.LayoutParams bl = new FrameLayout.LayoutParams(dp(32), dp(32), Gravity.TOP | Gravity.END);
        bl.setMargins(dp(10), dp(10), dp(10), dp(10));
        c.addView(badge, bl);
        ImageView mark = new ImageView(this);   // an update waits (an arrow), or the game needs something first (a tool)
        mark.setBackground(Ui.round(Ui.col(this, R.color.bn_banana), dp(999), 0, 0));
        mark.setPadding(dp(5), dp(5), dp(5), dp(5));
        mark.setElevation(dp(2));
        mark.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        mark.setVisibility(View.GONE);
        FrameLayout.LayoutParams ml = new FrameLayout.LayoutParams(dp(28), dp(28), Gravity.TOP | Gravity.END);
        ml.setMargins(dp(10), dp(10), dp(10), dp(10));
        c.addView(mark, ml);
        meta.setVisibility(View.GONE);
        meta.addView(st);
        c.addView(meta);
        TileInfo info = new TileInfo(name, st, open);
        info.ov = ov; info.badge = badge; info.ring = ring; info.mark = mark;
        c.setTag(info);
        c.setForeground(ring(22, true));
        c.setFocusable(true);
        c.setClickable(true);
        c.setContentDescription(name);
        final boolean[] was = {true};   // a touch on a tile that is not the selected one only selects it; on the selected one it plays, as the controller's A
        c.setOnClickListener(v -> {
            boolean first = v.isInTouchMode() && layoutNow == HomeLayout.ROW && !was[0];
            was[0] = true;
            if (moveId != null || layoutNow != HomeLayout.ROW) open.onClick(v);   // in move mode the tap places the lifted game; the grid and the list open the game's page
            else if (!first) primary(info);
        });
        c.setOnLongClickListener(v -> { open.onClick(v); return true; });   // a game's tile: gameCard makes this the options menu
        c.setOnTouchListener((v, e) -> { if (e.getActionMasked() == android.view.MotionEvent.ACTION_DOWN) { was[0] = selectedTile == c; selectTile(c, false); } return false; });   // a touch selects it (it grows) before the tap
        st.addTextChangedListener(new android.text.TextWatcher() {
            @Override public void beforeTextChanged(CharSequence a, int b, int d, int e) { }
            @Override public void onTextChanged(CharSequence a, int b, int d, int e) { }
            @Override public void afterTextChanged(android.text.Editable e) { c.post(() -> overlay(info)); }
        });
        overlay(info);
        return c;
    }

    /** A game's cover for a dialog or a page's header: the player's own, else the game's icon (when it is read), else its letter */
    TextView cover(Game g, int sizeDp) {
        TextView t = Ui.tile(this, g.name, sizeDp);
        if (!Covers.show(t, g)) GameMeta.load(this, g, m -> { if (m.icon != null) Ui.tileIcon(t, m.icon); });
        return t;
    }

    private View gameCard(Game g) {
        TextView st = Ui.status(this, Tx.s(R.string.home_checking), R.color.bn_text_2);
        st.setTag(ST_HIDDEN);
        LinearLayout meta = new LinearLayout(this);
        meta.setOrientation(LinearLayout.VERTICAL);
        FrameLayout c = artTile(g.name, st, meta, v -> { if (moveId != null) tapMove(g); else manage(g); });   // in move mode a tap places the lifted game
        c.setOnLongClickListener(v -> { optionsMenu(g); return true; });   // the game's options (workTile puts the job's sheet back on the tile being prepared)
        TextView tile = (TextView) c.getChildAt(0);
        ((TileInfo) c.getTag()).game = g;
        if (ExperimentalGames.available() && experimentalCard(g)) {
            ((TileInfo) c.getTag()).experimental = true;
            c.setContentDescription(g.name + ", " + Tx.s(R.string.game_experimental));
            if (layoutNow != HomeLayout.LIST) {
                FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
                lp.setMargins(dp(6), 0, dp(6), dp(10));
                c.addView(ExperimentalGames.badge(this), lp);
            }
        }
        boolean ownCover = Covers.show(tile, g);   // the player's own cover wins over the game's icon
        GameMeta.load(this, g, m -> {
            if (m.icon != null && !ownCover) Ui.tileIcon(tile, m.icon);
            TileInfo ti = (TileInfo) c.getTag();
            ti.version = m.version;
            HomeLayout.caption(ti);   // the grid's and the list's second line
            if (selected() == ti) aboutUpdate();
        }, id -> editionResolved(g, id));   // with the edition switch on, program 1's icon
        if (Profile.of(g.titleId) == null) {   // no profile in this APK: it cannot run here (Profile.missing says why); the page still has its folders, saves and Remove
            state(st, Tx.s(R.string.common_not_in_this_app_version), R.color.bn_danger, 0);
            return c;
        }
        // The action a state needs (check sets its label and click), else Play: the main button under the row and the controller's A run it (primary)
        Ui.Action act = Ui.action(this, 0, "", Ui.Kind.PRIMARY, v -> launch(g));
        ((TileInfo) c.getTag()).act = act;
        TileInfo info = (TileInfo) c.getTag();
        info.recheck = () -> {
            while (meta.getChildCount() > 1) meta.removeViewAt(1);   // the chips of the last check
            info.update = null;
            invalidateGame(g.titleId);
            act.setText("");
            act.setIcon(0);
            act.setOnClickListener(v -> launch(g));
            st.setOnClickListener(null);
            st.setClickable(false);
            st.setContentDescription(null);
            shaderProgress.remove(st);
            check(g, st, act, meta, info);
        };
        check(g, st, act, meta, info);
        return c;
    }

    /** No game yet: what to do, and the button that does it */
    private View emptyHint() {
        LinearLayout v = new LinearLayout(this);
        v.setOrientation(LinearLayout.VERTICAL);
        v.setGravity(Gravity.CENTER);
        TextView t = games.isEmpty() ? Ui.heading(this, Tx.s(R.string.home_add_a_game_to_start)) : Ui.small(this, Tx.s(R.string.experimental_hidden));
        t.setGravity(Gravity.CENTER);
        v.addView(t, Ui.fill());
        if (!games.isEmpty()) return v;
        TextView sub = Ui.small(this, Tx.s(R.string.home_empty_text));
        sub.setGravity(Gravity.CENTER);
        Ui.add(v, sub, 4);
        Ui.add(v, Ui.button(this, Tx.s(R.string.home_add_game), Ui.Kind.PRIMARY, x -> addGame()), 16, Ui.wrap());
        return v;
    }

    // ---- Sample games (test builds): what Home looks like with games, without any ----

    private static final String[][] DEMO = {
            {"Mario Kart World", "Ready", "#2B6FD1"}, {"Donkey Kong Bananza", "Ready", "#E8A317"}, {"Zelda: Ocarina of Time", "Needs setup", "#2E9D5B"},
            {"Pok\u00e9mon Pokopia", "Update available", "#C0392B"}, {"Star Fox", "Setting up\u2026", "#6C5CE7"}, {"Mario Tennis Fever", "Not in this app version", "#8A5A2B"},
            {"Splatoon Raiders", "Updating shaders", "#D35400"}, {"Metroid Prime 4", "Checking shaders", "#16A085"}};

    private void refreshDemo() {
        gameBox.removeAllViews();
        selectedTile = null;
        workTiles.clear();
        ViewGroup row = homeBox();
        for (String[] d : DEMO) {
            boolean bad = d[1].startsWith("Not"), ready = !bad && !d[1].startsWith("Needs") && !d[1].startsWith("Setting up");
            TextView st = Ui.status(this, d[1], bad ? R.color.bn_danger : ready && !d[1].equals("Update available") ? R.color.bn_leaf : R.color.bn_accent);
            st.setTag(d[1].contains("ing shaders") ? ST_SOFT | ST_WORKING : ready && !d[1].equals("Update available") ? ST_HIDDEN : ready ? ST_SOFT : 0);   // sample tiles: the kind of state, as the real ones
            if (d[1].startsWith("Updating")) shaderProgress.put(st, 0.4f);
            FrameLayout c = artTile(d[0], st, new LinearLayout(this), v -> gameSettings(new Game(d[0].startsWith("Donkey") ? "040074A01BF12000" : "0000000000000000", d[0], "/sdcard/Download/demo/" + d[0], "/sdcard/Download/demo/pack")));   // the sample opens a real game page (the first sample has the APK's profile, so every tab shows)
            TextView tile = (TextView) c.getChildAt(0);
            tile.setBackground(Ui.round(android.graphics.Color.parseColor(d[2]), dp(22), 0, 0));
            tile.setTextColor(android.graphics.Color.WHITE);
            addTile(row, c);
            if (d[1].startsWith("Setting up")) workTile(c);   // the sample of a game being prepared: a ring that goes round
        }
        startSelection(row, false);
    }

    /** Why a game cannot start as it is, in a few words (unfinished or busy pack code, another game build, no current shader library), and whether Prepare fixes it */
    private static final class Problem {
        final String label;
        final boolean prepare;   // Prepare (on the phone, from the dump) makes what is missing
        boolean working;       // something is being made now: the tile shows its moving bar
        boolean shadersOnly;   // only the shader library is missing
        boolean playable;      // ... and an older library of the same ABI plays while the update makes it (Pack.playableLibrary)
        boolean legacy;        // ... or only one made before versioned updates, played with a warning (Pack.legacyLibrary)
        boolean onDemand;      // no library to play on at all, but the shader layer covers the game: Play starts it and the shaders are built as it runs (Pack.shadersOnDemand); Prepare shaders is optional
        boolean anyway;        // Play still starts it after a warning (an untested game version, another version's RomFS: MainActivity.launch)
        boolean resume;        // a Prepare beside the dump stopped part way: the button continues it
        boolean repick;        // the game's file is gone (GameFile): the button picks it again
        File saveGone;         // the picked save folder is gone: the button asks (the app's save, or pick the folder again)
        ShaderState.Off off = ShaderState.Off.NONE;   // "Shaders needed" with no library to play on: why the shader layer does not let it play now (the switch, a line, the folder)
        String reason = "";    // one short line under the state: why, and what the button does
        String detail = "";    // the technical part (what was compared: build IDs, the pack's error, its folder), in the card's Details and the log

        Problem(String label, boolean prepare) { this.label = label; this.prepare = prepare; }
    }

    /** The card's short state when the game cannot start as it is; null when it can */
    private Problem problem(Game g, HomeState result) {
        File pd = new File(g.packDir), gd = new File(g.gameDir);
        File saveGone = Folders.goneSave(this, g);
        if (saveGone != null) {   // a picked save folder that is gone: the start would make a new empty save there, so it asks first
            Problem s = new Problem(Tx.s(R.string.prepare_save_folder_gone), false);
            s.saveGone = saveGone;
            s.reason = Folders.saveGoneText(this, g, saveGone);
            s.detail = saveGone.getPath();
            return s;
        }
        String gone = gone(g);
        if (gone != null) {   // deleted, moved, renamed (or, for a .nup used where it is, its permission taken back): nothing else can be told
            Problem s = new Problem(Tx.s(R.string.home_game_file_gone), false);
            s.repick = true;
            s.reason = GameFile.goneText(gd.getName());
            s.detail = gone;
            return s;
        }
        Pack p;
        String readError = null;
        try { p = Pack.read(pd); } catch (IOException e) { p = null; readError = e.getMessage(); }
        result.pack = p;
        String unfinished = p == null ? null : p.unfinishedModule();
        if (p == null || unfinished != null) {
            boolean dump = Ondevice.isDump(gd);
            // Why it needs preparing, so the card does not only say "Needs preparing": no pack yet, one that cannot be read, code left unfinished, or a Prepare that
            // stopped part way (its job beside the dump: the button continues it rather than asking to start over)
            Job j = stoppedJob(gd, g.titleId);
            Problem s = new Problem(j != null ? Tx.s(R.string.home_preparing_not_finished) : dump ? Tx.s(R.string.home_needs_preparing) : p == null ? Tx.s(R.string.home_no_pack) : Tx.s(R.string.home_pack_unfinished), dump || j != null);
            s.resume = j != null;
            s.reason = dump || j != null ? PrepareText.needsPreparing(pd.isDirectory() && readError != null && new File(pd, "pack.tsv").isFile(), unfinished != null, j != null)
                    : Tx.s(R.string.home_this_game_has_no_pack_3);
            s.detail = (j != null ? j.statusText(false) + "\n\n" : "") + (readError != null ? readError : unfinished + ".android.key is missing: the rewrite of " + unfinished + " did not finish.")
                    + "\nPack: " + pd + (j != null ? "\n" + j.errorDetail() : "");
            return s;
        }
        if (PackCheck.rewriting(this, pd, gd, p.titleId) != null) { Problem w = new Problem(Tx.s(R.string.home_preparing), false); w.working = true; return w; }
        // Resolving the version reads module headers. Reuse it for the code check too.
        result.version = p.gameVersion(gd);
        BuildCheck.Result b = BuildCheck.build(p, gd, result.version);
        if (!b.ok()) {
            boolean dump = Ondevice.isDump(gd);
            android.util.Log.w("nxnative", g.titleId + " " + g.gameDir + " with pack " + g.packDir + ": " + b.label() + ": " + b.detail);
            Problem s = new Problem(b.label(), dump && (b.kind == BuildCheck.Kind.OTHER_BUILD || b.kind == BuildCheck.Kind.MISSING));   // Prepare makes a pack of the dump's build; it cannot fix unreadable files, an unsupported build or another version's data
            s.anyway = b.kind == BuildCheck.Kind.UNSUPPORTED || b.kind == BuildCheck.Kind.ROMFS;
            s.reason = s.anyway ? Tx.s(R.string.home_unsupported_version_parts_of_the) : s.prepare ? Tx.s(R.string.home_the_pack_is_for_another) : "";
            s.detail = b.message + "\n\n" + b.detail + "\nPack: " + pd;
            return s;
        }
        String libraryIssue = Pack.libraryProblem(pd, g.titleId);
        if (libraryIssue == null) return null;
        boolean dump = result.dump = Ondevice.isDump(gd);
        if (Pack.shadersOnDemand(pd, g.titleId, Prefs.layerEnv(this, g.titleId))) {
            // Never blocks Play: the layer builds what the game asks for while it runs (LayerWatch), and the game page offers Prepare shaders for the whole set (GameSettings)
            Problem s = new Problem(Tx.s(R.string.home_ready), false);
            s.onDemand = true;
            s.shadersOnly = true;
            s.reason = Tx.s(R.string.prepare_no_shaders_yet) + " " + Tx.s(dump ? R.string.prepare_build_all_makes_set : R.string.prepare_import_library_makes_set);
            s.detail = libraryIssue;
            return s;
        }
        Problem s = new Problem(Tx.s(R.string.game_shaders_needed), dump);
        s.shadersOnly = true;
        s.playable = Pack.playableLibrary(pd, g.titleId) != null;
        s.legacy = !s.playable && Pack.legacyLibrary(pd, g.titleId) != null;
        if (!s.playable && !s.legacy) {
            // why the game cannot build them as it plays (the switch, a line of its own, no folder to build in, not a Switch 2 title) and what the player can do: ShaderState
            s.off = GameSettings.layerOff(this, pd, g.titleId);
            s.reason = GameSettings.neededText(pd, g.titleId, s.off, dump);
            s.detail = libraryIssue;
        }
        return s;
    }

    /** Why a game's file or folder is gone, for Details; null when it is there (or cannot be told: no All files access for a game read by its path) */
    String gone(Game g) {
        File gd = new File(g.gameDir);
        if (PickedNup.is(this, g.gameDir)) return PickedNup.problem(this, gd);
        boolean readable = Environment.isExternalStorageManager() || CopyPlan.inApp(AppStorage.root(this), g.gameDir);
        return GameFile.gone(gd.exists(), readable) ? Tx.s(R.string.err_path_is_not_there, gd.getPath()) : null;
    }

    /** A Prepare of this dump that stopped part way (its job.json beside the dump, not done), else null */
    private static Job stoppedJob(File dump, String titleId) {
        File f = Job.fileOf(DumpCheck.workOf(dump, titleId));
        try {
            Job j = f.isFile() ? Job.read(f) : null;
            return j != null && !"done".equals(j.state()) && !j.state().isEmpty() ? j : null;
        } catch (IOException e) {
            return null;
        }
    }

    // ---- The checks of Home's games that still run. After an app update they can take a while (a changed rewriter: every module is read again), so after a moment Home says how
    // many are done and the tiles still waiting carry the small ring; a normal start is over before that and shows nothing ----
    private final java.util.Set<TileInfo> checks = new java.util.LinkedHashSet<>(), checksShown = new java.util.HashSet<>();
    private int checksAll, checksGeneration;
    private long checksFrom;
    private boolean checksSlow;
    private TextView checksLine;
    private final Runnable checksReveal = () -> { checksSlow = true; for (TileInfo ti : new ArrayList<>(checks)) checking(ti); checksSay(); };

    /** Rebind pending work to the new tiles without restarting either queue. */
    private void checksRestart() {
        checksGeneration++;
        checks.clear();
        checksShown.clear();
        checksSlow = false;
        updateUi.removeCallbacks(checksReveal);
        checksSay();
    }

    private void checksSay() {
        if (checksLine == null) return;
        boolean on = checksSlow && !checks.isEmpty();
        if (on) checksLine.setText(Tx.s(R.string.home_checking_games, checksAll - checks.size(), checksAll));
        else checksLine.setText("");
        checksLine.setVisibility(on ? View.VISIBLE : getResources().getConfiguration().screenWidthDp < 600 ? View.GONE : View.INVISIBLE);   // in the top row it keeps the dock at the end
    }

    /** A tile with nothing else to say yet says that it is being checked, not Ready */
    private void checking(TileInfo ti) {
        if (!checksSlow || !checks.contains(ti) || (kindOf(ti.st) & ST_HIDDEN) == 0) return;
        checksShown.add(ti);
        state(ti.st, Tx.s(R.string.home_checking), R.color.bn_text_2, ST_SOFT | ST_WORKING);
        overlay(ti);
    }

    /** A game's check is over: what the tile says is its state */
    private void checked(TileInfo ti) {
        if (!checks.remove(ti)) return;
        if (checksShown.remove(ti)) { state(ti.st, Tx.s(R.string.home_ready), R.color.bn_leaf, ST_HIDDEN); overlay(ti); }
        checksSay();
        if (checks.isEmpty()) updateUi.removeCallbacks(checksReveal);
        if (checks.isEmpty()) android.util.Log.i("nxnative", "Home: " + checksAll + " game(s) checked in " + (android.os.SystemClock.elapsedRealtime() - checksFrom) + " ms");
    }

    private static final HomeChecks<HomeState> homeChecks = new HomeChecks<>();

    private static final class HomeState {
        String packDir, version;
        File other;
        Problem problem;
        Pack pack;   // handed to CODE, released before caching
        boolean dump, auto, layerFills, automatic;
        long[] files;
    }

    void invalidateGame(String title) { homeChecks.invalidate(title); }

    /** Detect external replacements on return without opening any game, module or shader library. */
    private long[] fileStamp(Game g) {
        return HomeChecks.stamp(new File(g.gameDir), new File(g.packDir), BuildConfig.NX_DMSH_VK_CHAIN, Folders.goneSave(this, g) != null);
    }

    private void checkChangedFiles() {
        java.util.Map<Game, HomeChecks.Entry<HomeState>> snapshot = new java.util.LinkedHashMap<>();
        for (Game g : games) {
            HomeChecks.Entry<HomeState> e = homeChecks.find(g.gameDir);
            if (e != null && e.result() != null) snapshot.put(g, e);
        }
        if (snapshot.isEmpty()) return;
        Background.LOOK.execute(() -> {
            List<Game> changed = new ArrayList<>();
            snapshot.forEach((g, e) -> {
                HomeState state = e.result();
                if (!java.util.Arrays.equals(state.files, fileStamp(resolved(g, state)))) changed.add(g);
            });
            runOnUiThread(() -> {
                if (isDestroyed()) return;
                boolean dirty = false;
                for (Game g : changed) {
                    if (homeChecks.find(g.gameDir) != snapshot.get(g)) continue;
                    invalidateGame(g.titleId);
                    dirty = true;
                }
                if (dirty) refresh();
            });
        });
    }

    private List<String> checkInputs(Game g) {
        return java.util.Arrays.asList(g.packDir, Prefs.folder(this, "pack_" + g.titleId), Prefs.folder(this, "save_" + g.titleId),
                Prefs.savesRoot(this), Prefs.layerEnv(this, g.titleId), Boolean.toString(Prefs.autoShaderUpdate(this)),
                Boolean.toString(Environment.isExternalStorageManager()), getResources().getConfiguration().getLocales().toLanguageTags());
    }

    private void check(Game card, TextView st, Ui.Action play, LinearLayout info, TileInfo ti) {
        HomeChecks.Entry<HomeState> previous = homeChecks.find(card.gameDir);
        HomeChecks.Entry<HomeState> entry = homeChecks.get(card.gameDir, card.titleId, checkInputs(card));
        ti.check = entry;
        boolean pending = !entry.complete();
        if (pending && checks.isEmpty()) {
            checksAll = 0;
            checksFrom = android.os.SystemClock.elapsedRealtime();
            checksSlow = false;
            updateUi.removeCallbacks(checksReveal);
            updateUi.postDelayed(checksReveal, 800);
        }
        if (pending && checks.add(ti)) checksAll++;
        // A cached result can start an update. Attach all tiles before running those callbacks.
        int generation = checksGeneration;
        Runnable bind = () -> {
            if (generation != checksGeneration || ti.check != entry || homeChecks.find(card.gameDir) != entry || isDestroyed()) return;
            entry.bind(result -> {
                if (isDestroyed() || generation != checksGeneration || ti.check != entry) return;
                showState(result, resolved(card, result), st, play, info, ti);
                if (pending) checking(ti);
            }, update -> {
                if (isDestroyed() || generation != checksGeneration || ti.check != entry) return;
                checked(ti);
                if (update) showCodeUpdate(resolved(card, entry.result()), st, ti);
            });
        };
        if (entry.result() == null) bind.run();
        else updateUi.post(bind);
        if (entry == previous) return;
        Background.STATE.add(ti.check, () -> {
            Game g = Folders.repack(this, card);
            String restamped = Pack.restamp(new File(g.packDir), g.titleId);
            if (restamped != null) android.util.Log.i("nxnative", g.titleId + ": shader library v-" + restamped + " taken over as v-" + BuildConfig.NX_DMSH_VK_CHAIN + " (restamp)");
            HomeState result = new HomeState();
            result.packDir = g.packDir;
            Problem problem = result.problem = problem(g, result);
            if (problem != null) {
                result.other = Folders.packWithLibrary(this, g);
                result.auto = problem.shadersOnly && problem.prepare;
                if (problem.playable && problem.prepare) {
                    result.layerFills = Pack.shaderLayerFills(new File(g.packDir), g.titleId, Prefs.layerEnv(this, g.titleId));
                    result.automatic = !result.layerFills && Pack.deltaAutomatic(new File(g.packDir), g.titleId);
                }
            }
            result.files = fileStamp(g);
            Pack pack = result.pack;
            result.pack = null;
            boolean code = problem == null || problem.onDemand;
            runOnUiThread(() -> {
                if (homeChecks.find(card.gameDir) != entry) return;
                entry.publish(result);
                if (!code) { entry.finish(false); return; }
                Background.CODE.add(entry, () -> {
                    boolean old = Boolean.FALSE.equals(PackCheck.code(this, pack, new File(g.gameDir), result.version));
                    boolean update = old && Ondevice.ownPack(new File(g.gameDir), pack.dir, g.titleId);
                    runOnUiThread(() -> { if (homeChecks.find(card.gameDir) == entry) entry.finish(update); });
                });
            });
        });
    }

    private static Game resolved(Game card, HomeState result) {
        return card.packDir.equals(result.packDir) ? card : new Game(card.titleId, card.name, card.gameDir, result.packDir, card.used);
    }

    private void showState(HomeState result, Game g, TextView st, Ui.Action play, LinearLayout info, TileInfo ti) {
        Problem problem = result.problem;
        File other = result.other;
        checksShown.remove(ti);   // the state below is the game's own
        // An APK update's new shaders: made in the background with no question when the pack's older library is one the delta manifest knows (Ondevice.autoUpdate)
        if (result.auto) Ondevice.autoUpdate(this, new File(g.gameDir), new File(g.packDir), g.titleId, result.dump);
        if (problem == null) state(st, Tx.s(R.string.home_ready), R.color.bn_leaf, ST_HIDDEN);
        else if (problem.onDemand) state(st, problem.label, R.color.bn_leaf, ST_HIDDEN);   // Play starts it; the layer builds the shaders as it runs
        else if (problem.playable && !problem.prepare) state(st, PrepareText.READY_OLDER(), R.color.bn_leaf, ST_SOFT);   // not a dump: nothing is updated on the phone (the page says where new ones come from)
        else if (problem.playable && Ondevice.sampling(new File(g.packDir))) { state(st, PrepareText.CHECKING_SHADERS(), R.color.bn_leaf, ST_SOFT | ST_WORKING); updating.put(st, g); sampleSeen.add(st); updateTick(); updateUi.removeCallbacks(sampleRun); updateUi.postDelayed(sampleRun, 2000); }   // the quick check of the older library (Ondevice.sampledKeep): the card follows it
        else if (problem.playable && result.layerFills) state(st, Tx.s(R.string.home_ready), R.color.bn_leaf, ST_HIDDEN);   // the layer builds what the older library lacks: no "update" to nag about
        else if (problem.playable && !result.automatic) state(st, Tx.s(R.string.home_ready_update), R.color.bn_accent, ST_SOFT);   // an optional shader update (no manifest row, or a large delta): the game's page offers it (GameSettings.shaderUpdateCard)
        else if (problem.playable && !Prefs.autoShaderUpdate(this) && !Ondevice.busy(this)) state(st, Tx.s(R.string.home_ready_update), R.color.bn_accent, ST_SOFT);   // Update shaders automatically is off: nothing started, the game's page updates them
        else if (problem.playable) { state(st, Tx.s(R.string.home_ready_updating_shaders), R.color.bn_leaf, ST_SOFT | ST_WORKING); updating.put(st, g); updateTick(); }   // the count follows (updateTick)
        else if (problem.legacy) state(st, Tx.s(R.string.home_ready_shaders_need_one_update), R.color.bn_accent, ST_SOFT);
        else state(st, problem.label, problem.prepare || problem.anyway ? R.color.bn_accent : R.color.bn_danger, problem.working ? ST_WORKING : 0);
        if (problem != null && !problem.playable && !problem.legacy && !problem.onDemand && (!problem.reason.isEmpty() || !problem.detail.isEmpty())) {   // why, and what the chip does, behind a badge
            TextView why = Ui.warnChip(this, Tx.s(R.string.home_why), problem.label, problem.reason);
            why.setOnClickListener(v -> Ui.explain(this, problem.label, problem.reason.isEmpty() ? problem.label : problem.reason, problem.detail).setPositiveButton(android.R.string.ok, null).show());
            LinearLayout.LayoutParams wl = Ui.wrap();
            wl.topMargin = dp(6);
            info.addView(why, wl);
        }
        // an update the game plays without: offered beside Play (an older library that nothing replaces by itself, or that wants one update)
        if (problem != null && problem.prepare && (problem.legacy || problem.playable && !updating.containsKey(st)
                && !result.layerFills)) ti.update = () -> updateShaders(g);
        // an untested build: Play asks first (launch)
        if (problem != null && problem.saveGone != null) {
            play.setText(Tx.s(R.string.home_fix_the_save_folder));
            play.setOnClickListener(v -> Folders.saveGoneDialog(this, g, problem.saveGone));
            st.setOnClickListener(v -> play.performClick());   // the state chip does what the state needs
            st.setContentDescription(play.label.getText() + ": " + st.getText());
        }
        if (problem != null && problem.repick) {
            play.setText(Tx.s(R.string.home_pick_it_again));
            play.setIcon(R.drawable.ic_add);
            play.setOnClickListener(v -> relink(g));
            st.setOnClickListener(v -> play.performClick());   // the state chip does what the state needs
            st.setContentDescription(play.label.getText() + ": " + st.getText());
        }
        if (other != null) {   // the player decides: a tap shows the pack and takes it for this card (Folders.usePack)
            TextView n = Ui.warnChip(this, Tx.s(R.string.home_other_pack_has_shaders), Tx.s(R.string.home_other_pack_has_shaders), "");
            n.setOnClickListener(v -> Ui.explain(this, Tx.s(R.string.home_other_pack_has_shaders), Tx.s(R.string.home_other_pack_has_shaders_message, g.name), Tx.s(R.string.home_other_pack_details, g.packDir, other))
                    .setPositiveButton(Tx.s(R.string.home_use_that_pack), (d, w) -> new Thread(() -> { Folders.usePack(this, g, other); runOnUiThread(this::refresh); }, "nx-use-pack").start())
                    .setNegativeButton(Tx.s(R.string.common_cancel), null).show());
            LinearLayout.LayoutParams wl = Ui.wrap();
            wl.topMargin = dp(6);
            info.addView(n, wl);
        }
        if (problem != null && problem.legacy) {   // Play stays Play; a chip says why the shaders want one more update
            TextView n = Ui.warnChip(this, Tx.s(R.string.home_shaders_need_one_update), Tx.s(R.string.home_shaders_need_one_update), ShaderLibs.legacyWarning(problem.prepare));
            LinearLayout.LayoutParams wl = Ui.wrap();
            wl.topMargin = dp(6);
            info.addView(n, wl);
        }
        if (problem != null && problem.prepare && !problem.playable && !problem.legacy) {   // the big button prepares (Ondevice asks first and says what it will make)
            play.setText(problem.resume ? Tx.s(R.string.home_continue_preparing) : problem.shadersOnly ? Tx.s(R.string.common_prepare_shaders) : Tx.s(R.string.common_prepare));
            play.setIcon(R.drawable.ic_build);
            play.setOnClickListener(v -> { if (!needAccess(new File(g.gameDir))) Ondevice.prepare(this, new File(g.gameDir), false); });
            st.setOnClickListener(v -> play.performClick());   // the state chip does what the state needs
            st.setContentDescription(play.label.getText() + ": " + st.getText());
        }
        overlay(ti);   // the buttons under the row follow what the check found
    }

    private void showCodeUpdate(Game g, TextView st, TileInfo ti) {
        // The app's own pack whose code older tools made (an APK update changed the rewriter or the profile's patches): updated in the background, no question;
        // the card says so like a shader update. Play stays on: the new code is swapped in only when the rewrite is complete
        if (Ondevice.autoCodeUpdate(this, new File(g.gameDir), new File(g.packDir))) {
            state(st, Tx.s(R.string.home_ready_updating_game_code), R.color.bn_leaf, ST_SOFT | ST_WORKING);
            updating.put(st, g); updateTick();
            ti.update = null;
        } else {
            boolean stopped = Ondevice.codeUpdateTried(new File(g.gameDir)) && !Ondevice.busy(this);   // started this run and the code is still not new (stopped, failed): nothing starts it again by itself
            state(st, Tx.s(stopped ? R.string.home_ready_game_code_update_stopped : R.string.home_ready_game_code_update_waits), stopped ? R.color.bn_accent : R.color.bn_leaf, ST_SOFT);
            // a tap runs Prepare again either way (it asks first): the chip may wait for a game or a job that is stuck, and a chip that does nothing when tapped is the report this answers
            ti.update = () -> { if (!needAccess(new File(g.gameDir))) Ondevice.prepare(this, new File(g.gameDir), true); };
        }
        overlay(ti);
    }

    /** The optional shader update from the game's page: Home, then Prepare (Ondevice asks first and says what it will make) */
    void updateShaders(Game g) { page(false); Ondevice.prepareShaders(this, new File(g.gameDir), true); }

    /** The optional "Prepare shaders" of a game that starts with no library (GameSettings): Home, then Prepare shaders for the whole set (Ondevice asks first and says what it will make) */
    void prepareShaders(Game g) { page(false); Ondevice.prepareShaders(this, new File(g.gameDir), false); }

    /** A game's page (a tap or long press on its tile; GameSettings): its settings, saves and storage under tabs, Play in its header */
    private void manage(Game g) { GameSettings.open(this, g); }
    void manageGame(Game g) { manage(g); }   // Switch2Home

    /**
     * A game's page, its Saves tab (save backups in &lt;Switch2&gt;/save-backups/&lt;id&gt;/, verified; a restore backs up the current save first: SaveUi, SaveStore) or its
     * Storage tab: Prepare again from a dump, the pack as one .zip out and in (PackUi, PackZip: an import goes into the app's packs/&lt;id&gt; and is checked before
     * it replaces anything), its folders, the home screen shortcut, its log, its facts (title ID, folders) under a closed Details, and Remove from list apart at the
     * bottom (asked first; it deletes nothing on the storage). An action that works on Home's card (Prepare, Remove) goes back to Home first
     */
    void gameTab(LinearLayout content, Game g, boolean savesTab) {
        String noProfile = Profile.missing(g.titleId, g.name);
        if (savesTab) {
            LinearLayout saves = Ui.add(content, Ui.listCard(this), 16);
            saves.addView(new Ui.Setting(this, "💾", Tx.s(R.string.home_back_up_saves), v -> SaveUi.backup(this, g)).value(SaveUi.backupLine(this, g)).chevron(this).view);
            saves.addView(new Ui.Setting(this, "♻️", Tx.s(R.string.home_restore_saves), v -> SaveUi.restoreList(this, g)).value(Tx.s(R.string.home_from_a_backup_the_current)).chevron(this).view);
            saves.addView(new Ui.Setting(this, "📥", Tx.s(R.string.home_import_save), v -> SaveUi.importPick(this, g)).value(Tx.s(R.string.home_a_zip_or_a_save)).chevron(this).view);
            if (noProfile == null)
                saves.addView(new Ui.Setting(this, "📦", Tx.s(R.string.bcat_import), v -> BcatUi.pick(this, g))
                        .value(Tx.s(R.string.bcat_next_launch)).chevron(this).view);
            File save = Folders.userSave(this, g);   // the save of the user games start with (Back up / Restore / Import act on it)
            TextView where = Ui.add(content, Ui.small(this, Tx.s(R.string.home_the_save_at, save != null ? save.getPath() : Tx.s(R.string.home_not_set))), 6);
            where.setTextSize(12);
            Ui.copyOnHold(where);
            where.setPadding(dp(4), 0, dp(4), 0);
            return;
        }
        // What the dump holds: base, updates, DLC (DumpLayout.contents, read off the main thread: a .nup's TOC is hashed)
        Ui.add(content, Ui.section(this, Tx.s(R.string.home_game_files)), 16);
        LinearLayout files = Ui.add(content, Ui.listCard(this), 6);
        TextView reading = Ui.small(this, Tx.s(R.string.home_reading_the_game_files));
        reading.setPadding(dp(10), dp(10), dp(10), dp(10));
        files.addView(reading);
        new Thread(() -> {
            List<DumpLayout.Item> items = DumpLayout.contents(new File(g.gameDir), Profile.of(g.titleId));
            runOnUiThread(() -> {
                if (isFinishing()) return;
                files.removeAllViews();
                for (DumpLayout.Item it : items) {
                    String emoji = it.kind.equals("base") ? "🎮" : it.kind.equals("update") ? "⬆️" : it.kind.equals("dlc") ? "🧩" : "⚠️";
                    Ui.Setting s = new Ui.Setting(this, emoji, it.title, null).value(it.detail);
                    if (it.kind.equals("problem")) s.status(it.title);
                    s.view.setClickable(false);
                    s.view.setFocusable(false);
                    files.addView(s.view);
                }
            });
        }, "nx-game-files").start();
        Ui.add(content, Ui.section(this, Tx.s(R.string.home_pack)), 16);
        LinearLayout pack = Ui.add(content, Ui.listCard(this), 6);
        if (Ondevice.isDump(new File(g.gameDir)) && noProfile == null)
            pack.addView(new Ui.Setting(this, "🔁", Tx.s(R.string.common_prepare_again), v -> { page(false); Ondevice.prepare(this, new File(g.gameDir), true); }).value(Tx.s(R.string.home_remakes_what_does_not_fit)).chevron(this).view);
        if (noProfile != null && Ondevice.isDump(new File(g.gameDir)) && !"fake".equals(BuildConfig.NX_PACK_ENGINE))
            pack.addView(new Ui.Setting(this, "📄", Tx.s(R.string.prepare_survey), v -> Ondevice.survey(this, g))
                    .value(Tx.s(R.string.prepare_survey_detail)).chevron(this).view);
        if (Ondevice.shows(g))   // its card is the progress card: the job's own Manage (Forget, the deletes)
            pack.addView(new Ui.Setting(this, "⏳", Tx.s(R.string.common_preparing), v -> { page(false); Ondevice.manageJob(this); }).value(Tx.s(R.string.home_forget_the_job_or_delete)).chevron(this).view);
        pack.addView(new Ui.Setting(this, "📦", Tx.s(R.string.home_export_pack), v -> PackUi.exportPick(this, g)).value(Tx.s(R.string.home_one_zip_into_a_folder)).chevron(this).view);
        if (noProfile == null)
            pack.addView(new Ui.Setting(this, "📲", Tx.s(R.string.common_import_pack), v -> PackUi.importPick(this, g)).value(Tx.s(R.string.home_a_zip_or_a_pack)).chevron(this).view);
        pack.addView(new Ui.Setting(this, "📁", Tx.s(R.string.common_folders), v -> Folders.dialog(this, g)).value(Tx.s(R.string.common_game_pack_and_save_folders)).chevron(this).view);
        Ui.add(content, Ui.section(this, Tx.s(R.string.home_more)), 16);
        LinearLayout more = Ui.add(content, Ui.listCard(this), 6);
        if (noProfile == null && Shortcuts.supported(this))
            more.addView(new Ui.Setting(this, "🏠", Tx.s(R.string.home_add_to_home_screen), v -> Shortcuts.pin(this, g)).value(Tx.s(R.string.home_a_shortcut_that_starts_this)).chevron(this).view);
        more.addView(new Ui.Setting(this, "📨", Tx.s(R.string.common_share_log), v -> shareLog(g.titleId)).value(Tx.s(R.string.home_this_game_s_newest_log)).chevron(this).view);
        if (g.titleId.matches("[0-9A-F]{16}"))
            more.addView(new Ui.Setting(this, "📤", Tx.s(R.string.home_pipeline_export), v -> exportPipelines(g.titleId))
                .value(Tx.s(R.string.home_pipeline_detail)).chevron(this).view);
        String lp = Pack.libraryProblem(new File(g.packDir), g.titleId);
        File save = Folders.save(this, g);
        Ui.Details info = Ui.details(this, Tx.s(R.string.home_game_details, g.titleId,
                PickedNup.is(this, g.gameDir) ? Tx.s(R.string.home_nup_in_place, new File(g.gameDir).getName()) : g.gameDir + (Nx.isNx(new File(g.gameDir).getName()) ? " (.nx)" : Nup.isNup(new File(g.gameDir)) ? Tx.s(R.string.home_nup) : ""),
                g.packDir, lp == null ? Tx.s(R.string.home_shaders_present, BuildConfig.NX_DMSH_VK_CHAIN) : lp, save != null ? save.getPath() : Tx.s(R.string.home_not_set)));
        info.text.setTextSize(12);
        Ui.add(content, info, 8);
        LinearLayout remove = Ui.add(content, Ui.listCard(this), 14);
        remove.addView(new Ui.Setting(this, "➖", Tx.s(R.string.home_remove_from_list), v -> { page(false); confirmRemove(g); }).value(Tx.s(R.string.home_remove_from_list_text)).chevron(this).view);
        Ui.Setting del = new Ui.Setting(this, "🗑️", Tx.s(R.string.home_delete_game), v -> GameDelete.ask(this, g)).value(Tx.s(R.string.home_delete_game_hint)).chevron(this);
        del.title.setTextColor(Ui.col(this, R.color.bn_danger));
        remove.addView(del.view);
    }

    private void openAccessSettings() {
        try {
            startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName())));
        } catch (Exception e) {
            startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
        }
    }

    /** A game in app storage (Copy into the app, GameCopy) or a .nup picked in place (PickedNup: its stand-in path is in app storage) is read without All files access */
    boolean needAccess(File game) { return (game == null || !CopyPlan.inApp(AppStorage.root(this), game.getPath())) && needAccess(); }

    /** Whether Home's access card is worth showing: no game yet, or one that is read where it is by its path */
    private boolean listNeedsAccess() {
        List<Game> l = Game.load(this);
        if (l.isEmpty()) return true;
        for (Game g : l) if (!CopyPlan.inApp(AppStorage.root(this), g.gameDir)) return true;
        return false;
    }

    /** A game copied into the app (Add game › Copy into the app): it is added as a picked one */
    void copied(File game) {
        Toast.makeText(this, Tx.s(R.string.home_copied_into_the_app, game.getName()), Toast.LENGTH_LONG).show();
        gamePicked(game);
    }

    boolean needAccess() {
        if (Environment.isExternalStorageManager()) return false;
        new PadFocus.Builder(this).setTitle(Tx.s(R.string.home_allow_file_access)).setMessage(Tx.s(R.string.home_the_app_needs_all_files))
                .setPositiveButton(Tx.s(R.string.common_open_settings), (d, w) -> openAccessSettings()).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        return true;
    }

    void pickFolder(int request, String title) {
        Toast.makeText(this, title, Toast.LENGTH_LONG).show();
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        i.putExtra(DocumentsContract.EXTRA_INITIAL_URI, Uri.parse("content://com.android.externalstorage.documents/document/primary%3A"));
        startActivityForResult(i, request);
    }

    /**
     * Add game: one file (.nup, .nx, .nsp: NUP.md, NX.md), a games folder, or Switch files (.nsp / .xci with update and DLC: NspExtract). A folder is always a games folder (GamesFolders): kept, its games added now and new
     * ones found later; a picked folder that is itself a dump (base/, updates/) is that game (GamesFolder's rule), so there is no second way to add a folder
     */
    void addGame() {
        if (!Environment.isExternalStorageManager()) { addWithoutAccess(); return; }
        addSheet(this::pickNup, false);
    }

    /** Add game: a folder or one file, each a card that says what happens with it; without All files access, the way to it as a third */
    private void addSheet(Runnable file, boolean access) {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        AlertDialog[] d = new AlertDialog[1];
        box.addView(new Ui.Setting(this, "📁", Tx.s(R.string.add_folder), v -> { d[0].dismiss(); pickGamesFolder(); }).value(Tx.s(R.string.add_folder_text)).chevron(this).view);
        box.addView(new Ui.Setting(this, "📄", Tx.s(R.string.add_file), v -> { d[0].dismiss(); file.run(); }).value(Tx.s(access ? R.string.add_file_text_here : R.string.add_file_text)).chevron(this).view);
        // ours: the console's own files with update and DLC, read with the user's keys (NspExtract); it reads and writes by path, so only with All files access
        if (!access) box.addView(new Ui.Setting(this, "🗃️", Tx.s(R.string.add_switch_files), v -> { d[0].dismiss(); pickNsp(); }).value(Tx.s(R.string.add_switch_files_text)).chevron(this).view);
        if (access) box.addView(new Ui.Setting(this, "🔓", Tx.s(R.string.home_allow_all_files_access), v -> { d[0].dismiss(); openAccessSettings(); }).value(Tx.s(R.string.add_access_text)).chevron(this).view);
        d[0] = Ui.sheet(this, Tx.s(R.string.home_add_game), box).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /**
     * Add game without All files access: a .nup is used where it is (PickedNup: the picker's read permission, kept; nothing copied); a games folder is read through
     * the picker's grant, and a dump folder found in it (the game opens its RomFS files by path, which the grant does not give) is offered to be copied into the
     * app's own storage (lookForGames: GameCopy.copyDump); or the user turns All files access on to read dumps where they are
     */
    private void addWithoutAccess() {
        addSheet(this::pickNupHere, true);
    }

    /**
     * Dump folders a games folder holds that the app cannot read where they are (no All files access: the game reads its RomFS files by path): copy one into the
     * app's own storage (GameCopy.copyDump), over the summary of the look. Nothing when there are none
     */
    private void offerCopies(List<String[]> dumps) {
        if (dumps.isEmpty()) return;
        String[] names = new String[dumps.size()];
        for (int i = 0; i < names.length; i++) names[i] = dumps.get(i)[2];
        new PadFocus.Builder(this).setTitle(Tx.s(R.string.home_a_dump_folder_copied_into))
                .setItems(names, (d, w) -> GameCopy.copyDump(this, Uri.parse(dumps.get(w)[0]), dumps.get(w)[1]))
                .setNeutralButton(Tx.s(R.string.home_allow_all_files_access), (d, w) -> openAccessSettings())
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** Add game › A games folder: the folder picker (GamesFolders); the picked folder is kept and looked through at once */
    void pickGamesFolder() {
        Toast.makeText(this, Tx.s(R.string.games_folders_pick), Toast.LENGTH_LONG).show();
        startActivityForResult(GamesFolders.pickIntent(), PICK_GAMES_FOLDER);
    }

    /** A picked games folder: its read permission kept, then its games looked for (off the main thread) */
    private void gamesFolderPicked(Uri tree) {
        String t;
        try { t = GamesFolders.add(this, tree); } catch (IOException e) { error(e.getMessage()); return; }
        refreshSettings();
        lookForGames(GamesFolder.Trigger.ADDED, List.of(t));
    }

    /**
     * Looks through the games folders (trees: these only; null: all) off the main thread (Background.LOOK: one look at a time), checks what it found as Add game
     * does for several games (checkGames), and says on the main thread what it added and what it could not (added). The start look says nothing when it found
     * nothing new; Look for new games says so in a toast; a folder just added says when it holds no game
     */
    void lookForGames(GamesFolder.Trigger t, List<String> trees) { lookForGames(t, trees, false); }

    private void lookForGames(GamesFolder.Trigger t, List<String> trees, boolean rescan) {
        Ui.Working w = t == GamesFolder.Trigger.START ? null : new Ui.Working(this, Tx.s(R.string.scan_title), Tx.s(R.string.scan_reading), true);
        Background.LOOK.execute(() -> {
            GamesFolders.Outcome o = GamesFolders.look(this, t, trees);
            List<Pick> picks = o.add.isEmpty() ? new ArrayList<>() : checkGames(o.add, false, w);
            List<Game> cards = Game.load(this);   // a look never replaces a card: a game of the same title and build as one on Home (another copy of it) is left out
            picks.removeIf(k -> k.id != null && k.error == null && !GameList.matches(cards, k.id, k.game.getPath(), k.key, Game::key).isEmpty());
            runOnUiThread(() -> {
                if (w != null) w.close();
                if (isFinishing()) return;
                if (rescan) {
                    homeChecks.clear();
                    Background.STATE.clear();
                    Background.CODE.clear();
                }
                if (!picks.isEmpty() || !o.problems.isEmpty()) { added(picks, false, o.problems); offerCopies(o.copyable); return; }
                if (rescan || o.moved > 0) refresh();
                if (t == GamesFolder.Trigger.LOOK) Toast.makeText(this, Tx.s(R.string.games_folders_nothing_new), Toast.LENGTH_LONG).show();
                else if (t == GamesFolder.Trigger.ADDED && o.games == 0)
                    new PadFocus.Builder(this).setTitle(Tx.s(R.string.home_no_game_added)).setMessage(Tx.s(R.string.games_folders_no_game, trees == null || trees.isEmpty() ? "" : GamesFolders.name(trees.get(0))))
                            .setPositiveButton(android.R.string.ok, null).show();
                else if (t == GamesFolder.Trigger.ADDED) Toast.makeText(this, Tx.s(R.string.games_folders_nothing_new), Toast.LENGTH_LONG).show();
            });
        });
    }

    /** The file picker for a .nup used where it is (PickedNup) */
    void pickNupHere() {
        Toast.makeText(this, Tx.s(R.string.home_pick_your_game_s_nup), Toast.LENGTH_LONG).show();
        startActivityForResult(PickedNup.pickIntent(), PICK_NUP_HERE);
    }

    /** The card whose gone file is being picked again (relink): the next picked game goes to it */
    private Game relinkFor;

    /**
     * Pick the file again for a card whose file is gone (GameFile): a .nup with the file picker (used where it is without All files access, by its path with it), a
     * dump folder with the folder picker (All files access). The picked file takes the card's place when it holds the same game (relinkTo)
     */
    void relink(Game g) {
        boolean nup = Nup.extOf(g.gameDir) != null;
        if (!nup && needAccess()) return;
        relinkFor = g;
        if (!nup) pickFolder(PICK_GAME, Tx.s(R.string.home_pick_dump_folder_again, g.name));
        else if (Environment.isExternalStorageManager()) pickNup();
        else pickNupHere();
    }

    /** The picked file in the card's place (its pack, settings and saves stay: they belong to the card and its title ID), when it holds the same game */
    private void relinkTo(Game g, File game) {
        new Thread(() -> {
            String id = null, err;
            try { id = Pack.playableIdOf(game); err = GameFile.relinkProblem(g.titleId, g.name, id, game.getName()); } catch (IOException e) { err = e.getMessage(); }
            if (err == null) {
                synchronized (Game.class) {
                    List<Game> list = Game.load(this);
                    int i = GameFile.index(list, g.gameDir);
                    if (i >= 0) list.set(i, new Game(g.titleId, g.name, game.getPath(), g.packDir, list.get(i).used));
                    else list.add(new Game(g.titleId, g.name, game.getPath(), g.packDir, g.used));
                    Game.save(this, list);
                }
                if (!game.getPath().equals(g.gameDir)) PickedNup.forget(this, new File(g.gameDir));   // the old .nup's permission, when it was one used where it is
            } else if (!game.getPath().equals(g.gameDir)) PickedNup.forget(this, game);   // a picked file of another game: not kept
            String fe = err;
            runOnUiThread(() -> {
                if (isFinishing()) return;
                if (fe != null) { error(fe); return; }
                Toast.makeText(this, Tx.s(R.string.home_game_now_uses, g.name, game.getName()), Toast.LENGTH_LONG).show();
                refresh();
            });
        }, "nx-relink").start();
    }

    /** A .nup picked to use where it is: its permission kept and the file opened off the main thread, then added as any picked game */
    private void nupHere(Uri u) {
        new Thread(() -> {
            File f = null;
            String err = null;
            boolean streamed = false;
            try { f = PickedNup.picked(this, u); } catch (PickedNup.Streamed e) { err = e.getMessage(); streamed = true; } catch (IOException e) { err = e.getMessage(); }
            File ff = f;
            String fe = err;
            boolean fs = streamed;
            runOnUiThread(() -> {
                if (isFinishing()) return;
                if (ff == null) {
                    relinkFor = null;
                    AlertDialog.Builder b = Ui.explain(this, Tx.s(R.string.home_cannot_use_this_file), fe, u.toString()).setNegativeButton(android.R.string.ok, null);
                    if (fs) b.setPositiveButton(Tx.s(R.string.home_copy_into_the_app), (d, w) -> GameCopy.copyNup(this, u));
                    b.show();
                    return;
                }
                if (relinkFor != null) { Game g = relinkFor; relinkFor = null; relinkTo(g, ff); return; }
                addAll(List.of(ff), true);
            });
        }, "nx-pick-nup").start();
    }

    /**
     * The system file picker for a .nup; its document is turned into its /storage path (PathUtil.documentToPath), as a picked folder is. A document without such a path
     * (Recent, Downloads) is used where it is (PickedNup), so the picker asks for a lasting read permission too
     */
    private void pickNup() {
        Toast.makeText(this, Tx.s(R.string.home_pick_your_game_s_nup), Toast.LENGTH_LONG).show();
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        i.putExtra(DocumentsContract.EXTRA_INITIAL_URI, Uri.parse("content://com.android.externalstorage.documents/document/primary%3A"));
        startActivityForResult(i, PICK_NUP);
    }

    /** The system file picker for one game's Switch files: its base game's .nsp or .xci, with its update and DLC files (several at once) */
    private void pickNsp() {
        if (!NspExtract.haveKeys(this)) {
            new PadFocus.Builder(this).setTitle(Tx.s(R.string.keys_first)).setMessage(Tx.s(R.string.keys_first_text))
                    .setPositiveButton(Tx.s(R.string.keys_import_prod), (d, w) -> NspExtract.pick(this, PICK_PROD_KEYS, Tx.s(R.string.keys_pick, "prod.keys"))).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            return;
        }
        Toast.makeText(this, Tx.s(R.string.add_switch_files_pick), Toast.LENGTH_LONG).show();
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*").putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
        i.putExtra(DocumentsContract.EXTRA_INITIAL_URI, Uri.parse("content://com.android.externalstorage.documents/document/primary%3A"));
        startActivityForResult(i, PICK_NSP);
    }

    /** Picked Switch files (one or several documents) → their /storage paths, extracted into a dump folder (NspExtract), which is then added as a picked dump */
    private void nspPicked(Intent data) {
        List<Uri> uris = new ArrayList<>();
        ClipData clip = data.getClipData();
        if (clip != null) for (int k = 0; k < clip.getItemCount(); k++) uris.add(clip.getItemAt(k).getUri());
        else if (data.getData() != null) uris.add(data.getData());
        List<File> files = new ArrayList<>();
        for (Uri u : uris) {
            String p = PathUtil.documentToPath(u);
            if (p == null) { error(Tx.s(R.string.add_switch_files_no_path, String.valueOf(u))); return; }
            files.add(new File(p));
        }
        if (!files.isEmpty()) NspExtract.add(this, files, this::imported);
    }

    @Override public void onRequestPermissionsResult(int request, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(request, permissions, results);
        Ondevice.permissionResult(this, request);   // Prepare's notification question: the job starts whatever the answer
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == SAVE_PIPELINES) {
            String id = pipelineGame;
            pipelineGame = null;
            if (id != null && result == RESULT_OK && data != null && data.getData() != null)
                savePipelines(id, data.getData());
            return;
        }
        if (Ondevice.activityResult(this, request, result, data)) return;
        if (Covers.activityResult(this, request, result, data)) return;
        if (request == ReadinessActivity.REQUEST) { if (result == ReadinessActivity.FIX_DRIVER) GpuDriver.dialog(this, PICK_DRIVER); return; }   // its "Pick a GPU driver"
        if (request == PICK_NSP) { if (result == RESULT_OK && data != null) nspPicked(data); return; }   // several files come as ClipData, without getData()
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (request == PICK_PROD_KEYS || request == PICK_TITLE_KEYS) {
            String err = NspExtract.importKeys(this, data.getData(), request == PICK_TITLE_KEYS);
            if (err == null) Toast.makeText(this, Tx.s(R.string.keys_imported, request == PICK_TITLE_KEYS ? "title.keys" : "prod.keys"), Toast.LENGTH_LONG).show();
            else error(err);
            refreshSettings();
            return;
        }
        if (request == PICK_BG) {
            if (UiLook.pickBackground(this, data.getData())) { Prefs.background(this, 2); bananas.setLook(2); }
            else Toast.makeText(this, Tx.s(R.string.home_that_file_is_not_a), Toast.LENGTH_LONG).show();
            if (settingsPage) buildAgain();
            return;
        }
        if (request == UsersUi.PICK_PHOTO) {   // a player's own picture
            if (usersEdit != null && !UsersUi.setPhoto(this, usersEdit, data.getData())) Toast.makeText(this, Tx.s(R.string.settings_that_picture_could_not_be_read), Toast.LENGTH_LONG).show();
            userChanged();
            if (usersPage) buildAgain();
            return;
        }
        if (request == PICK_SND) {
            if (UiSound.pick(this, data.getData())) UiSound.select(this);
            else Toast.makeText(this, Tx.s(R.string.home_that_sound_could_not_be), Toast.LENGTH_LONG).show();
            if (settingsPage) buildAgain();
            return;
        }
        if (request == PICK_DRIVER) { GpuDriver.picked(this, data.getData()); return; }
        if (GameCopy.activityResult(this, request, data)) return;
        if (PackUi.documentResult(this, request, data.getData())) return;
        if (SaveUi.documentResult(this, request, data.getData())) return;
        if (BcatUi.documentResult(this, request, data.getData())) return;
        if (CheatsUi.documentResult(this, request, data.getData())) return;
        if (ModsUi.documentResult(this, request, data.getData())) return;
        if (request == PICK_NUP_HERE) { nupHere(data.getData()); return; }
        if (request == PICK_GAMES_FOLDER) { gamesFolderPicked(data.getData()); return; }
        if (request == PICK_NUP) {
            String p = PathUtil.documentToPath(data.getData());
            if (p == null) { nupHere(data.getData()); return; }   // Recent, Downloads: no path, but the file can be used where it is (PickedNup)
            gamePicked(new File(p));
            return;
        }
        if (request == PICK_DLL) {
            String err = Lsfg.install(this, data.getData());
            Toast.makeText(this, err == null ? Tx.s(R.string.home_lossless_dll_installed) : Tx.s(R.string.home_lossless_dll_not_installed, err), Toast.LENGTH_LONG).show();
            return;
        }
        String path = PathUtil.treeToPath(data.getData());
        if (path == null) { error(Tx.s(R.string.err_folder_not_on_storage, data.getData())); return; }
        File dir = new File(path);
        if (Folders.activityResult(this, request, dir)) return;
        if (PackUi.activityResult(this, request, dir)) return;
        if (request == PICK_GAME) gamePicked(dir);
        else if (request == PICK_PACK && pendingGame != null) { pendingPackPick = dir; addWithPack(pendingGame, pendingId, dir); }
    }

    /**
     * A picked game: one .nup, one dump folder (base/exefs/main.npdm or exefs/main.npdm), or a folder that holds games (PackFind.gamesIn: its .nup files and
     * dump subfolders), all of which are added (addAll); a folder with one game is that game
     */
    private File importGame;   // ours: the folder Add game › Switch files extracted: its Prepare starts with no question (added)

    /** Ours (user request 2026-11-18: pick the files, close the app, it is imported): an extracted game is added and prepared at once; with Home not in front, when it is */
    private void imported(File game) {
        if (!resumed) { NspExtract.later(this, game, null); return; }
        importGame = game;
        gamePicked(game);
    }

    private void gamePicked(File game) {
        if (relinkFor != null) { Game g = relinkFor; relinkFor = null; relinkTo(g, game); return; }
        if (Nup.isNup(game) || Nup.wrongCase(game)) { nupPicked(game); return; }
        if (Pack.npdmOf(game) != null) { addAll(List.of(game), true); return; }
        List<File> found = PackFind.gamesIn(game);
        if (found.size() == 1) { gamePicked(found.get(0)); return; }
        if (found.isEmpty()) {
            error(Tx.s(R.string.err_no_game_in_folder, game));
            return;
        }
        addAll(found, false);
    }

    /** A single .nup, .nsp or .nx (NUP.md, NX.md): its name and access checked here, the rest as every game (addAll) */
    private void nupPicked(File nup) {
        if (Nup.wrongCase(nup)) { error(Tx.s(R.string.err_nup_rename, nup.getName())); return; }
        if (!Nup.picked(nup) && !nup.canRead()) { error(Tx.s(R.string.err_cannot_be_read, nup.toString())); return; }
        addAll(List.of(nup), true);
    }

    /** What the background check of Add game found for one game */
    private static final class Pick {
        final File game;
        String id, name, error;   // error: why it cannot be added (unreadable, no profile in this APK), in a sentence
        String plain;             // an NSP this app does not read (Nsp.Refused): what to tell the player; error is then the technical detail
        boolean unsupported;      // no profile in this APK
        boolean dump;             // a dump Prepare starts from (Pack.isDump)
        PackFind.Found pack;      // a pack that plays now or after the automatic shader update (Folders.find), null: none
        boolean addChecked;       // addProblem ran in the background pass (several games): addError is its answer
        String addError;
        DumpLayout.Found found;   // without a pack: the version Prepare would start from, or why it cannot (DumpLayout.find)
        String key;               // its game build (Game.key: title, version, main's build ID), null when it cannot be told
        final List<Game> others = new ArrayList<>();   // Home's entries of the same title that are another dump (GameList.others): the user decides

        Pick(File game) { this.game = game; name = game.getName(); }
    }

    /**
     * Add game for one or more games: each is identified off the main thread (a .nup's TOC is hashed) with its best pack (Folders.find: the picked folder,
     * the app's, beside the game, &lt;id&gt;-work/&lt;any&gt; above it) and checked (PackCheck.blocking), then added on the main thread. A game with a pack that plays
     * now or after the automatic shader update is added with it, with no question. single: one picked game, as before: a dump without such a pack goes to Prepare
     * (Ondevice asks first; it offers an existing pack folder or Import pack… too), a one-version folder to the pack folder picker, and a problem is one message.
     * Several (a picked folder's games): a dump without a usable pack gets a card with its Prepare button (one job at a time is the user's to start), and one
     * message sums up what was added, what this app cannot run and what needs Prepare.
     * One card per game (GameList): the same file or the same title and build replaces its entry; another dump of a title on the list is asked about (single:
     * replace it or keep both) or kept beside it (several, said in the summary)
     */
    private void addAll(List<File> picked, boolean single) {
        Ui.Working w = new Ui.Working(this, Tx.s(single ? R.string.scan_one_title : R.string.scan_title), single ? picked.get(0).getName() : Tx.s(R.string.scan_reading), !single);
        new Thread(() -> {
            List<Pick> out = checkGames(picked, single, w);
            runOnUiThread(() -> { w.close(); if (!isFinishing() && !(single && w.stopped)) added(out, single, List.of()); });
        }, "nx-add-game").start();
    }

    /** addAll's checks of each game, off the main thread (they read the files): its title, profile, pack, and for several games whether its pack's RomFS is there */
    private List<Pick> checkGames(List<File> picked, boolean single, Ui.Working w) {
            List<Pick> out = new ArrayList<>();
            for (File g : picked) {
                if (w != null && w.stopped) break;   // Stop: what was checked so far is added, the rest is left out
                if (w != null && !single) w.step(g.getName(), out.size(), picked.size());
                Pick k = new Pick(g);
                out.add(k);
                if (Nup.wrongCase(g)) { k.error = Tx.s(R.string.err_nup_rename, g.getName()); continue; }
                try { k.id = Pack.playableIdOf(g); } catch (IOException e) {   // playableIdOf: program 0, else a program n > 0 this APK runs (a Switch 2 Edition)
                    k.error = e.getMessage();
                    if (e instanceof Nsp.Refused) k.plain = ((Nsp.Refused) e).plain;
                    android.util.Log.w("nxnative", "[RED] Add game: " + g.getName() + ": " + e);
                    continue;
                }
                String why = Profile.missing(k.id, single ? null : g.getName());
                if (why != null) {
                    k.unsupported = true;
                    k.error = why;
                    k.dump = single && Pack.isDump(g);
                    continue;
                }
                k.name = Profile.of(k.id).name;
                k.dump = Pack.isDump(g);
                String pp = Folders.pickedPack(this, k.id);
                File pd = pp == null ? null : new File(pp);
                try { if (pd != null && !Pack.read(pd).titleId.equals(k.id)) pd = null; } catch (IOException e) { pd = null; }
                k.pack = Folders.find(this, pd, g, k.id);
                if (k.pack == null) k.found = DumpLayout.find(g);   // no pack: whether Prepare can start from it (any layout), or why not (another build, incomplete)
                else if (!k.pack.pack.gameVersion(g).equals(k.pack.pack.version))   // the pack's build under another version number of this dump: the same code, played as it is
                    android.util.Log.i("nxnative", "Add game: " + g.getName() + " keeps the pack's build (version " + k.pack.pack.version + ") as version " + k.pack.pack.gameVersion(g) + ": same build IDs, same code");
                k.key = Game.key(g.getPath(), k.id);   // read here, off the main thread: the add takes the keys from the cache
                List<Game> list = Game.load(this);
                for (int i : GameList.others(list, k.id, g.getPath(), k.key, Game::key)) k.others.add(list.get(i));
                android.util.Log.i("nxnative", "Add game: " + g + " (" + k.id + ", " + k.key + "): " + (k.pack == null ? "no usable pack" : "pack " + k.pack.dir + (k.pack.tier == PackFind.READY ? " (ready)" : k.pack.tier == PackFind.ON_DEMAND ? " (shaders on demand)" : " (shader update)"))
                        + (k.others.isEmpty() ? "" : "; " + k.others.size() + " other dump(s) of it on the list"));
                if (!single && k.pack != null) { k.addChecked = true; k.addError = addProblem(g, k.id, k.pack.dir); }   // here, not on the main thread: it reads the game's file
            }
            return out;
    }

    /** What Add game found (added), and what a games folder look could not add (more: one sentence each), said in one message for several games */
    private void added(List<Pick> picks, boolean single, List<String> more) {
        if (single) {
            Pick k = picks.get(0);
            if (k.unsupported && k.id != null) {   // no profile in this APK: offer to download the game's support (GamePacks; without a download key it says why), then add the same file again
                GamePacks.offer(this, k.id, k.game.getName(), () -> addAll(java.util.Collections.singletonList(k.game), true));
                return;
            }
            if (k.error != null) {
                if (k.plain != null) Ui.explain(this, Tx.s(Nx.isNx(k.game.getName()) ? R.string.home_cannot_use_this_nx : R.string.home_cannot_use_this_nsp), k.plain, k.error)
                        .setPositiveButton(android.R.string.ok, null).show();
                else if (k.unsupported && k.dump && !"fake".equals(BuildConfig.NX_PACK_ENGINE))
                    new PadFocus.Builder(this).setMessage(k.error)
                            .setPositiveButton(Tx.s(R.string.prepare_survey), (d, w) -> Ondevice.survey(this, k.game, k.id, k.name))
                            .setNegativeButton(android.R.string.cancel, null).show();
                else error(k.error);
                return;
            }
            askReplace(k.name, k.game, k.others, replace -> {
                if (k.pack != null) { addWithPack(k.game, k.id, k.pack.dir, replace, true); return; }
                if (replace != null) removeEntries(replace);   // the user chose this dump: the other's card goes now (nothing is deleted), this one's comes with its pack
                if (k.found != null && k.found.error == null) {
                    if (k.found.build >= 0 && k.found.build != k.found.version)
                        android.util.Log.i("nxnative", "Add game: " + k.game.getName() + " " + DumpLayout.name(k.found.version) + " is " + Profile.of(k.id).buildName(k.found.build) + " by its build IDs");
                    boolean start = k.game.equals(importGame);   // ours: an import prepares with no question
                    if (start) importGame = null;
                    Ondevice.prepare(this, k.game, false, start);
                    return;
                }   // a dump of a supported build: Prepare makes its pack
                if (k.found != null && k.found.otherBuild) { Ondevice.prepare(this, k.game, false); return; }   // a build this app does not list: Prepare says so and offers Try anyway
                if (k.found != null && k.found.titleId != null && Profile.of(k.found.titleId) == null && !Profile.otherPrograms(k.found.titleId).isEmpty()) {
                    // program 0 has no profile here while a program n > 0 has (a Switch 2 Edition: DumpLayout checks the build through program 0): download program 0's support, then add again
                    GamePacks.offer(this, k.found.titleId, k.name, () -> addAll(java.util.Collections.singletonList(k.game), true));
                    return;
                }
                pendingGame = k.game;
                pendingId = k.id;
                String what = Nup.isNup(k.game) ? Nup.word(k.game) : "folder";
                // Why Prepare cannot start from it (another build than this app's, an incomplete dump), plainly; a pack made elsewhere can still be picked
                String why = k.found != null && k.found.error != null ? k.found.error
                        : Tx.s(R.string.home_no_pack_found_for_this, what);
                // A folder the app extracted itself (Add game › Switch files) that Prepare cannot use is deleted again: its gigabytes are of no use
                boolean other = k.found != null && k.found.version < 0 && k.found.titleId != null && Profile.of(k.found.titleId) != null && !DumpLayout.versions(k.game).isEmpty();
                if (k.game.getAbsolutePath().startsWith(NspExtract.gamesDir().getAbsolutePath() + File.separator)) { Job.deleteTree(k.game); why += "\n\n" + Tx.s(R.string.add_switch_files_deleted); }
                Ui.explain(this, other ? Tx.s(R.string.add_other_version, k.name) : Tx.s(R.string.home_no_pack_for_this_what, what), Tx.s(R.string.home_pick_a_pack_folder_hint, why, what),
                                k.found != null ? k.found.detail : "")
                        .setPositiveButton(android.R.string.ok, null)
                        .setNeutralButton(Tx.s(R.string.home_pick_a_pack_folder), (d, w) -> pickFolder(PICK_PACK, Tx.s(R.string.home_pick_the_pack_folder_android))).show();
            });
            return;
        }
        List<String> ok = new ArrayList<>(), unsupported = new ArrayList<>(), prepare = new ArrayList<>(), noPack = new ArrayList<>(), failed = new ArrayList<>(), twice = new ArrayList<>();
        Pick firstPick = null;   // the first game to set up: offered at once
        for (Pick k : picks) {
            if (k.unsupported) { unsupported.add(k.game.getName() + " (" + k.id + ")"); continue; }
            if (k.error != null) { failed.add(k.plain != null ? k.game.getName() + ": " + k.plain : k.error); continue; }
            if (k.pack != null) {
                String err = k.addChecked ? k.addError != null ? k.addError : put(k.game, k.id, k.pack.dir, null) : add(k.game, k.id, k.pack.dir, null);
                if (err == null) ok.add(k.pack.pack.name.isEmpty() ? k.name : k.pack.pack.name);
                else failed.add(k.game.getName() + ": " + err);
            } else if (k.dump) {
                cardFor(k.game, k.id);
                prepare.add(k.name);
                if (firstPick == null) firstPick = k;
            } else noPack.add(k.game.getName());
            if (!k.others.isEmpty() && (k.pack != null || k.dump)) twice.add(k.game.getName());
        }
        failed.addAll(more);
        refresh();
        final Pick first = firstPick;
        android.util.Log.i("nxnative", "Add game: added " + ok + ", needs setup " + prepare + ", not in this version " + unsupported + ", no pack " + noPack + ", failed " + failed + ", kept beside another " + twice);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        found(box, R.string.found_ready, R.color.bn_leaf, ok, null);
        found(box, R.string.found_setup, R.color.bn_accent, prepare, null);
        found(box, R.string.found_unsupported, R.color.bn_danger, unsupported, Tx.s(R.string.found_unsupported_text));
        found(box, R.string.found_no_setup, R.color.bn_danger, noPack, null);
        found(box, R.string.found_failed, R.color.bn_danger, failed, null);
        found(box, R.string.found_twice, R.color.bn_text_2, twice, Tx.s(R.string.found_twice_text));
        int n = ok.size() + prepare.size();
        AlertDialog.Builder b = Ui.sheet(this, n == 0 ? Tx.s(R.string.home_no_game_added) : Tx.n(R.plurals.found_n_added, n, n), box);
        if (first == null) b.setPositiveButton(android.R.string.ok, null);
        else b.setPositiveButton(prepare.size() == 1 ? Tx.s(R.string.setup_go) : Tx.s(R.string.found_set_up_name, first.name), (d, x) -> Ondevice.prepare(this, first.game, false)).setNegativeButton(Tx.s(R.string.found_later), null);
        b.show();
    }

    /** One group of the results of Add game: what it is, the games, and what to know about them */
    private void found(LinearLayout box, int label, int color, List<String> names, String note) {
        if (names.isEmpty()) return;
        Ui.add(box, Ui.status(this, Tx.s(label), color), box.getChildCount() == 0 ? 0 : 14);
        for (String s : names) Ui.add(box, Ui.body(this, s), 3);
        if (note != null) Ui.add(box, Ui.small(this, note), 3);
    }

    /**
     * Another dump of a game that is on the list (another file, another build or one that cannot be told): asks whether this one replaces it (its list entry
     * only; nothing is deleted) or both are kept. then gets the entries' game paths to replace, or null to keep them; nothing to ask: null at once
     */
    private void askReplace(String name, File game, List<Game> others, java.util.function.Consumer<List<String>> then) {
        if (others.isEmpty()) { then.accept(null); return; }
        List<String> dirs = new ArrayList<>();
        StringBuilder s = new StringBuilder();
        for (Game o : others) { dirs.add(o.gameDir); s.append("\n• ").append(o.gameDir); }
        new PadFocus.Builder(this).setTitle(Tx.s(R.string.home_replace_name, name))
                .setMessage(Tx.s(R.string.home_another_dump_message, name, s, game.getName()))
                .setPositiveButton(Tx.s(R.string.home_replace), (d, w) -> then.accept(dirs))
                .setNeutralButton(Tx.s(R.string.home_keep_both), (d, w) -> then.accept(null))
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** These game paths' list entries go (exact paths, as the list keeps them); nothing on the storage changes */
    private void removeEntries(List<String> gameDirs) {
        synchronized (Game.class) {
            List<Game> list = Game.load(this);
            list.removeIf(x -> gameDirs.contains(x.gameDir));
            Game.save(this, list);
        }
        refresh();
    }

    /**
     * The list entry of a game, made when it has none: a game that still needs its pack gets a card whose pack folder is the app's packs/&lt;id&gt;, where Prepare
     * and Import pack… put it (the card says "Needs preparing" and its button prepares). An existing entry of the same game (the same file, or the same title and
     * build: GameList.matches) is kept as it is
     */
    Game cardFor(File game, String id) {
        List<Game> list = Game.load(this);
        List<Integer> same = GameList.matches(list, id, game.getPath(), Game.key(game.getPath(), id), Game::key);
        if (!same.isEmpty()) return list.get(same.get(0));
        Profile p = Profile.of(id);
        Game g = Game.put(this, new Game(id, p == null ? id : p.name, game.getPath(), AppStorage.pack(this, id).getPath()));
        refresh();
        return g;
    }

    /** Prepare's "Use an existing pack…": the picked pack folder becomes the game's (addWithPack; remembered for this title like a pack picked in Folders) */
    void pickPackFor(File game, String id) {
        pendingGame = game;
        pendingId = id;
        pickFolder(PICK_PACK, Tx.s(R.string.common_pick_the_pack_folder_the));
    }

    private Toast addedToast;

    private boolean addWithPack(File game, String id, File packDir) { return addWithPack(game, id, packDir, null, true); }

    private boolean addWithPack(File game, String id, File packDir, List<String> replace, boolean announce) {
        int before = games.size();
        String err = add(game, id, packDir, replace);
        if (err != null) { error(err); return false; }
        if (packDir.equals(pendingPackPick)) Folders.pickedPack(this, id, packDir.getPath());   // a pack folder the user picked is remembered for this game's next pick and updates
        refresh();
        // Reopening, relinking and replacing a card all use this path. Only an addition grows the list.
        if (!announce || games.size() <= before) return true;
        String note = "";
        String lp = Pack.libraryProblem(packDir, id);
        if (lp != null) note += Pack.shadersOnDemand(packDir, id, Prefs.layerEnv(this, id)) ? " " + ShaderState.onDemandNote(Pack.isDump(game), !ShaderLibs.noShaderStep(id)) : " " + lp;
        String name;
        try { name = Pack.read(packDir).name; } catch (IOException e) { name = id; }
        if (addedToast != null) addedToast.cancel();
        addedToast = Toast.makeText(this, Tx.s(R.string.home_added_name, name.isEmpty() ? id : name) + note, Toast.LENGTH_LONG);
        addedToast.show();
        return true;
    }

    /**
     * The game into the list with this pack folder (Game.put: replacing the entries of the same file or the same title and build, and those in replace, which
     * the user chose to replace); null when added, else why not in a sentence
     */
    private String add(File game, String id, File packDir, List<String> replace) {
        String err = addProblem(game, id, packDir);
        return err != null ? err : put(game, id, packDir, replace);
    }

    /** Why the game cannot be added with this pack folder, null when it can (it reads the game's file: off the main thread for several games) */
    private String addProblem(File game, String id, File packDir) {
        Pack pack;
        try { pack = Pack.read(packDir); } catch (IOException e) { return e.getMessage(); }
        if (!pack.titleId.equals(id)) return "The setup is for " + pack.titleId + ", the game " + (Nup.isNup(game) ? Nup.word(game) : "folder") + " holds " + id + ".";
        String why = Profile.missing(id, pack.name.isEmpty() ? null : pack.name);
        if (why != null) return why;
        if (Nup.isNup(game)) {
            String romfs;
            try { romfs = pack.romfsPath(game); } catch (IOException e) { return Tx.s(R.string.err_game_cannot_be_used, game.getName(), e.getMessage()); }
            if (romfs == null) return Tx.s(R.string.err_game_has_no_romfs, game.getName(), pack.romfsSelector(), pack.version);
        } else if (pack.romfs(game) == null) return Tx.s(R.string.err_no_romfs_in, game.toString(), pack.romfsRel);
        return null;
    }

    /** The checked game into the list with this pack folder (Game.put); null, or why not when the pack cannot be read now */
    private String put(File game, String id, File packDir, List<String> replace) {
        Pack pack;
        try { pack = Pack.read(packDir); } catch (IOException e) { return e.getMessage(); }
        invalidateGame(id);
        Game.put(this, new Game(id, pack.name.isEmpty() ? id : pack.name, game.getPath(), packDir.getPath()), replace);
        return null;
    }

    /** Remove from the list (the Manage sheet): says exactly what goes (the list entry) and what stays (the folders and the saves) */
    private void confirmRemove(Game g) {
        File save = Folders.save(this, g);
        if (CopyPlan.isCopy(AppStorage.root(this), g.gameDir)) { confirmRemoveCopy(g, save); return; }
        Ui.confirmDanger(this, Tx.s(R.string.home_remove_name, g.name), null, List.of(Tx.s(R.string.keep_game_files), Tx.s(R.string.keep_setup), Tx.s(R.string.keep_saves)), Tx.s(R.string.home_remove_entry_message),
                Tx.s(R.string.common_remove), () -> {
                    List<Game> list = Game.load(this);
                    list.removeIf(x -> x.gameDir.equals(g.gameDir));
                    Game.save(this, list);
                    PickedNup.forget(this, new File(g.gameDir));   // a .nup used where it is: its read permission goes back (another entry of it keeps it)
                    refresh();
                });
    }

    /** A game copied into the app: Remove can take the copy too (it is the app's own, and only Remove can free its space short of uninstalling) */
    private void confirmRemoveCopy(Game g, File save) {
        Runnable drop = () -> { List<Game> list = Game.load(this); list.removeIf(x -> x.gameDir.equals(g.gameDir)); Game.save(this, list); refresh(); };
        new PadFocus.Builder(this).setTitle(Tx.s(R.string.home_remove_name, g.name))
                .setMessage(save != null ? Tx.s(R.string.home_remove_copy_message_save, g.gameDir, save.getPath()) : Tx.s(R.string.home_remove_copy_message, g.gameDir))
                .setPositiveButton(Tx.s(R.string.home_remove_only), (d, w) -> drop.run())
                .setNeutralButton(Tx.s(R.string.home_delete_the_copy), (d, w) -> Ui.confirmDanger(this, Tx.s(R.string.home_delete_the_copy_2), Tx.s(R.string.home_delete_copy_confirm, g.gameDir), Tx.s(R.string.home_delete), () -> {
                    drop.run();
                    if (!GameCopy.deleteCopy(this, new File(g.gameDir))) error(Tx.s(R.string.err_not_all_deleted, g.gameDir));
                }))
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    void launch(Game card) { launch(card, null); }

    private void launch(Game card, String runSave) {
        if (needAccess(new File(card.gameDir))) return;
        if (Edition.on(this, card.titleId) && Edition.offered(card)) {   // the card's edition switch: program 1 of its set, as a game of its own (Edition.forPlay reads its packs: off the main thread)
            new Thread(() -> {
                Game e = Edition.forPlay(this, card);
                runOnUiThread(() -> {
                    if (isFinishing() || isDestroyed()) return;
                    // ours: no pack of the Edition (the phone cannot make one): the Switch game starts, the switch stays as the player set it
                    if (e == null) Toast.makeText(this, Tx.s(R.string.home_edition_starts_switch), Toast.LENGTH_LONG).show();
                    launchGame(e != null ? e : card, runSave);
                });
            }, "nx-edition-pack").start();
            return;
        }
        launchGame(card, runSave);
    }

    /** Play for the game launch decided on (the card, or its edition's program 1) */
    private void launchGame(Game card, String runSave) { launchGame(card, runSave, false); }

    // Recheck the pack, saves and permissions after Prepare. Quick setup already chose how to handle shaders.
    void playPrepared(Game game, String runSave) {
        if (resumed && onHome() && !isFinishing() && !isDestroyed() && !needAccess(new File(game.gameDir)))
            launchGame(game, runSave, true);
    }

    private void launchGame(Game card, String runSave, boolean prepared) {
        Game g = Folders.repack(this, card);   // a remembered pack folder that is gone: the usual search instead
        if (addedToast != null) { addedToast.cancel(); addedToast = null; }
        File saveGone = runSave != null ? null : Folders.goneSave(this, g);
        if (saveGone != null) { Folders.saveGoneDialog(this, g, saveGone); return; }
        String gone = gone(g);
        if (gone != null) {
            Ui.explain(this, Tx.s(R.string.home_game_file_gone), GameFile.goneText(new File(g.gameDir).getName()), gone)
                    .setPositiveButton(Tx.s(R.string.home_pick_it_again), (d, w) -> relink(g)).setNeutralButton(Tx.s(R.string.home_remove), (d, w) -> confirmRemove(g)).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
            return;
        }
        String why = Profile.missing(g.titleId, g.name);
        if (why != null) { error(why); return; }
        if (SaveUi.busy(g.titleId)) { error(Tx.s(R.string.err_save_busy, g.name)); return; }
        if (PackUi.busy(g.titleId)) { error(Tx.s(R.string.err_pack_busy, g.name)); return; }
        if (BcatUi.busy(g.titleId)) { error(Tx.s(R.string.bcat_busy, g.name)); return; }
        File gd = new File(g.gameDir);
        boolean dump = Ondevice.isDump(gd);
        Runnable pickPack = () -> { pendingGame = gd; pendingId = g.titleId; pickFolder(PICK_PACK, Tx.s(R.string.common_pick_the_pack_folder_the)); };
        Pack p;
        try {
            p = Pack.read(new File(g.packDir));
        } catch (IOException e) {
            if (dump) packProblem(g, Tx.s(R.string.home_this_game_has_no_pack_2), e.getMessage(), pickPack, runSave);
            else Ui.explain(this, Tx.s(R.string.home_no_pack_for_this_game), Tx.s(R.string.home_this_game_has_no_pack), e.getMessage() + "\nPack: " + g.packDir)
                    .setPositiveButton(android.R.string.ok, null).show();
            return;
        }
        // The pack's code must be of the game build in the folder (else the game crashes at once): a plain message, and Prepare again from the dump, instead of a
        // start that cannot work. A build this app has not been tested with (a pack made with Try anyway, or elsewhere) or another version's RomFS can still start:
        // Play anyway, after a warning
        String bad = PackCheck.blocking(this, p, gd);
        if (bad != null) {
            BuildCheck.Result b = BuildCheck.build(p, gd);
            boolean untested = p.unfinishedModule() == null && PackCheck.rewriting(this, p.dir, gd, p.titleId) == null
                    && (b.kind == BuildCheck.Kind.UNSUPPORTED || b.kind == BuildCheck.Kind.ROMFS);
            if (!untested) {
                int cut = bad.indexOf("\n\n");   // BuildCheck: the build IDs that differ follow the sentence
                packProblem(g, cut > 0 ? bad.substring(0, cut) : bad, cut > 0 ? bad.substring(cut + 2) : "", pickPack, runSave);
                return;
            }
            if (!playAnyway.contains(g.gameDir)) {
                Ui.explain(this, Tx.s(R.string.home_unsupported_game_version), b.message + "\n\n" + (b.kind == BuildCheck.Kind.UNSUPPORTED ? PrepareText.UNSUPPORTED_WARNING() : PrepareText.ANYWAY_WARNING()), b.detail + "\nPack: " + g.packDir)
                        .setPositiveButton(Tx.s(R.string.home_play_anyway), (d, w) -> { playAnyway.add(g.gameDir); launch(g, runSave); })
                        .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
                return;
            }
            android.util.Log.w("nxnative", g.titleId + ": Play anyway: " + b.kind + ": " + b.detail);
        }
        File packDir = new File(g.packDir);
        String lp = Pack.libraryProblem(packDir, g.titleId);
        String env = Prefs.layerEnv(this, g.titleId);
        boolean onDemand = lp != null && Pack.shadersOnDemand(packDir, g.titleId, env);
        File older = lp != null && !onDemand ? Pack.playableLibrary(packDir, g.titleId) : null;
        boolean legacy = lp != null && !onDemand && older == null && Pack.legacyLibrary(packDir, g.titleId) != null;
        if (onDemand || older != null || legacy) {
            boolean build = dump && !ShaderLibs.noShaderStep(g.titleId);
            File manifest = new File(packDir, "pack.tsv");
            String revision = manifest.getAbsolutePath() + "@" + manifest.lastModified() + "@" + BuildConfig.NX_DMSH_VK_CHAIN
                    + (onDemand ? "@missing" : legacy ? "@legacy" : "@older");
            if (!prepared && (onDemand || build) && !Prefs.layerExplained(this, g.titleId, revision)) {
                boolean whilePlaying = onDemand || Pack.shaderLayerFills(packDir, g.titleId, env);
                String message;
                if (onDemand) message = PrepareText.LAYER_FIRST_RUN(!ShaderLibs.noShaderStep(g.titleId));
                else {
                    int delta = Ondevice.deltaShaders(packDir, g.titleId);
                    int count = delta >= 0 ? delta : Profile.of(g.titleId).shaderTotal;
                    message = PrepareText.recommendText(ShaderLibs.minutesText(count), whilePlaying);
                }
                PadFocus.Builder choice = new PadFocus.Builder(this);
                choice.setTitle(Tx.s(build ? R.string.prepare_prepare_shaders : R.string.home_shaders_build_as_you_play))
                        .setMessage(message)
                        .setNegativeButton(Tx.s(R.string.common_cancel), null);
                android.content.DialogInterface.OnClickListener play = (d, w) -> {
                    Prefs.markLayerExplained(this, g.titleId, revision);
                    start(g, runSave);
                };
                if (build) choice.setPositiveButton(Tx.s(R.string.common_prepare_shaders), (d, w) -> {
                    Ondevice.prepareForPlay(this, g, runSave, true);
                })
                        .setNeutralButton(Tx.s(whilePlaying ? R.string.game_build_while_playing : R.string.common_play), play);
                else choice.setPositiveButton(Tx.s(R.string.common_play), play);
                choice.show();
                return;
            }
            if (legacy && !build) Toast.makeText(this, ShaderLibs.legacyWarning(dump), Toast.LENGTH_LONG).show();
            start(g, runSave);
            return;
        }
        if (lp != null && GameSettings.layerOff(this, new File(g.packDir), g.titleId) == ShaderState.Off.SWITCH
                && Pack.libraryOf(new File(g.packDir)) == null) {   // only the player's switch keeps it from playing now: say so, and offer to turn it on
            AlertDialog.Builder b = new PadFocus.Builder(this).setTitle(Tx.s(R.string.home_shaders_missing))
                    .setMessage(GameSettings.neededText(new File(g.packDir), g.titleId, ShaderState.Off.SWITCH, dump))
                    .setPositiveButton(Tx.s(R.string.home_turn_on_and_play), (d, w) -> { Prefs.layerBuild(this, g.titleId, true); refresh(); launch(g, runSave); })
                    .setNegativeButton(Tx.s(R.string.common_cancel), null);
            if (dump) b.setNeutralButton(Tx.s(R.string.common_prepare), (d, w) -> Ondevice.prepareForPlay(this, g, runSave, false));
            else b.setNeutralButton(Tx.s(R.string.home_pick_pack_folder), (d, w) -> pickPack.run());
            b.show();
            return;
        }
        if (lp != null) {
            AlertDialog.Builder b = new PadFocus.Builder(this).setTitle(Tx.s(R.string.home_shaders_missing))
                    .setMessage((dump ? Ondevice.shadersText(new File(g.packDir), g.titleId) : Tx.s(R.string.home_without_them_the_game_draws))
                            + "\n\n" + lp)
                    .setNeutralButton(Tx.s(R.string.home_pick_pack_folder), (d, w) -> pickPack.run()).setNegativeButton(Tx.s(R.string.common_cancel), null);
            if (dump) b.setPositiveButton(Tx.s(R.string.common_prepare), (d, w) -> Ondevice.prepareForPlay(this, g, runSave, false));
            else b.setPositiveButton(Tx.s(R.string.home_start_anyway), (d, w) -> start(g, runSave));
            b.show();
            return;
        }
        start(g, runSave);
    }

    /** The games Play anyway was chosen for in this process (an untested game version): asked once per launcher start, not at every Play */
    private static final java.util.Set<String> playAnyway = new java.util.HashSet<>();

    /** A pack that cannot run with this game folder: why (its technical part in Details), then Prepare again from the dump (the default), or another pack folder */
    private void packProblem(Game g, String why, String detail, Runnable pickPack, String runSave) {
        File gd = new File(g.gameDir);
        boolean dump = Ondevice.isDump(gd);
        AlertDialog.Builder b = Ui.explain(this, Tx.s(R.string.home_the_pack_cannot_start_this), why + (dump ? Tx.s(R.string.home_n_nprepare_again_rewrites_the) : ""),
                        (detail.isEmpty() ? "" : detail + "\n") + "Pack: " + g.packDir)
                .setNegativeButton(Tx.s(R.string.common_cancel), null).setNeutralButton(Tx.s(R.string.home_pick_pack_folder), (d, w) -> pickPack.run());
        if (dump) b.setPositiveButton(Tx.s(R.string.common_prepare_again), (d, w) -> Ondevice.prepareForPlay(this, g, runSave, false));
        b.show();
    }

    private void start(Game g, String runSave) {
        ExperimentalGames.confirm(this, g, () -> startConfirmed(g, runSave), () -> {});
    }

    private void startConfirmed(Game g, String runSave) {
        Ondevice.playTakesLead(this);   // a running shader check stops and waits at the front of the line; the game does not wait for it
        Game.touch(this, g);   // the entry played last is the one kept if the list ever holds this game twice
        List<String> shownIds = new ArrayList<>();
        for (Game x : recentGames()) shownIds.add(x.orderId());
        Prefs.gameOrder(this, GameOrder.front(shownIds, g.orderId()));   // Home is a recency list: the game played last comes first
        Intent intent = new Intent(this, GameActivity.class).putExtra("title_id", g.titleId).putExtra("name", g.name).putExtra("game", g.gameDir).putExtra("pack", g.packDir);
        if (runSave != null) intent.putExtra("run_save", runSave);
        if (getIntent().getBooleanExtra("no_pause", false)) intent.putExtra("no_pause", true);
        if (getIntent().getBooleanExtra("show_when_locked", false)) intent.putExtra("show_when_locked", true);   // a test run over the lock screen (GameActivity)
        GameReturn.remember(this, g.titleId, g.name, g.gameDir, g.packDir);   // the app's icon goes back to this game while it runs
        startActivity(intent);
    }

    /** The overlay's master switch and its items (Overlay.rows); the main screen's switch follows the master switch */
    private void overlayItems() {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        Overlay.rows(this, box, null, null);   // the default of every game without its own
        Ui.sheet(this, Tx.s(R.string.settings_overlay), box).setPositiveButton(Tx.s(R.string.common_done), null).setOnDismissListener(d -> refreshSettings()).show();
    }

    private String resLabel() { return Prefs.manualWindow(this) ? Prefs.windowName(Prefs.window(this), true) : Tx.s(R.string.game_auto); }

    /** Game resolution: the window size the host gives the game (DM_WINDOW), from the next start */
    private void gameRes() {
        String[] names = new String[Prefs.WINDOW_NAMES.length + 1];
        names[0] = Tx.s(R.string.game_auto);
        System.arraycopy(Prefs.WINDOW_NAMES, 0, names, 1, Prefs.WINDOW_NAMES.length);
        int i = Prefs.manualWindow(this) ? 1 + java.util.Arrays.asList(Prefs.WINDOWS).indexOf(Prefs.window(this)) : 0;
        Ui.choice(this, Tx.s(R.string.common_resolution), Tx.s(R.string.settings_help_resolution)).setSingleChoiceItems(names, i, (d, w) -> { Prefs.window(this, w == 0 ? null : Prefs.WINDOWS[w - 1]); refreshSettings(); d.dismiss(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    static String capLabel(int v) { return v < 0 ? Tx.s(R.string.home_default) : v == 0 ? Tx.s(R.string.game_the_game_s_own) : v + " fps"; }

    /** The frame rate cap the next start uses (Prefs.fpsCap, DM_FPS_TARGET); the in-game panel changes it while the game runs */
    private void fpsCap() {
        int cur = Prefs.fpsCap(this), n = Prefs.FPS_CAPS.length;
        String[] labels = new String[n + 1];
        labels[0] = capLabel(-1);
        int checked = 0;
        for (int k = 0; k < n; k++) {
            int v = Prefs.FPS_CAPS[k];
            labels[k + 1] = capLabel(v);
            if (v == cur) checked = k + 1;
        }
        Ui.choice(this, Tx.s(R.string.common_frame_rate_cap), Tx.s(R.string.settings_help_frame_rate_cap))
                .setSingleChoiceItems(labels, checked, (d, w) -> { Prefs.fpsCap(this, w == 0 ? -1 : Prefs.FPS_CAPS[w - 1]); refreshSettings(); d.dismiss(); })
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** Frame generation's settings and the Lossless.dll found (or a manual pick when it is in none of the known places) */
    private void frameGen() {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        File dll = BuildConfig.NX_LSFG ? Lsfg.find(this) : null;
        Lsfg.rows(this, box, Lsfg.note + (dll != null ? "" : Tx.s(R.string.game_put_dll_in_documents)), () -> {}, null);   // the default of every game without its own
        if (BuildConfig.NX_LSFG) Ui.add(box, Ui.small(this, Tx.s(R.string.home_ported_from_eden_gpl_3)), 10);
        AlertDialog.Builder b = Ui.sheet(this, Tx.s(R.string.home_frame_generation), box).setPositiveButton(Tx.s(R.string.common_done), null).setOnDismissListener(d -> refreshSettings());
        if (BuildConfig.NX_LSFG)   // the DLL is LSFG's alone: no pick without LSFG in this build
            b.setNeutralButton(Tx.s(R.string.home_pick_lossless_dll), (d, w) -> {
                Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
                startActivityForResult(i, PICK_DLL);
            });
        b.show();
    }

    private void exportPipelines(String id) {
        if (exportingPipelines) return;
        exportingPipelines = true;
        new Thread(() -> {
            File out = new File(getCacheDir(), PipelineExport.name(id));
            int rows;
            try {
                rows = PipelineExport.write(new File(getExternalFilesDir(null), "temp/" + id), id, out);
            } catch (IOException e) { rows = -1; }
            int count = rows;
            runOnUiThread(() -> {
                exportingPipelines = false;
                if (isFinishing() || isDestroyed()) return;
                if (count <= 0) { error(Tx.s(count == 0 ? R.string.home_pipeline_empty : R.string.home_pipeline_error)); return; }
                new PadFocus.Builder(this).setTitle(Tx.s(R.string.home_pipeline_export))
                        .setMessage(Tx.s(R.string.home_pipeline_content, count))
                        .setPositiveButton(Tx.s(R.string.home_pipeline_save), (dialog, which) -> {
                            pipelineGame = id;
                            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                                    .setType("text/plain").putExtra(Intent.EXTRA_TITLE, out.getName()), SAVE_PIPELINES);
                        })
                        .setNeutralButton(Tx.s(R.string.home_pipeline_share), (dialog, which) -> LogProvider.share(this, out, null))
                        .setNegativeButton(R.string.common_cancel, null).show();
            });
        }, "nx-pipeline-export").start();
    }

    private void savePipelines(String id, Uri uri) {
        new Thread(() -> {
            try (java.io.OutputStream dest = getContentResolver().openOutputStream(uri, "wt")) {
                if (dest == null) throw new IOException();
                java.nio.file.Files.copy(new File(getCacheDir(), PipelineExport.name(id)).toPath(), dest);
            } catch (IOException | SecurityException e) {
                runOnUiThread(() -> { if (!isFinishing() && !isDestroyed()) error(Tx.s(R.string.home_pipeline_error)); });
                return;
            }
            runOnUiThread(() -> Toast.makeText(this, Tx.s(R.string.home_pipeline_saved), Toast.LENGTH_SHORT).show());
        }, "nx-pipeline-save").start();
    }

    private void shareLog() { shareLog((String) null); }

    /** The newest log of a game (titleId), or of any run (null) */
    private void shareLog(String titleId) {
        File log = LogProvider.newest(this, titleId);
        if (log == null) { error(titleId == null ? Tx.s(R.string.home_no_log_yet) : Tx.s(R.string.home_no_log_of_this_game)); return; }
        shareLog(log);
    }

    /** One log file */
    void shareLog(File log) { shareLog(log, null); }

    /** One log file, with its digest beside it when there is one (ExitWatch's notice: the log of the run that ended and LogDigest's text of it) */
    void shareLog(File log, File digest) { LogProvider.share(this, log, digest); }

    /** A web page (a rule's doc from ExitWatch's notice) in the phone's browser */
    void openLink(String url) {
        try { startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url))); }
        catch (android.content.ActivityNotFoundException e) { error(Tx.s(R.string.err_no_app_can_open, url)); }
    }

    void error(String msg) { new PadFocus.Builder(this).setMessage(msg).setPositiveButton(android.R.string.ok, null).show(); }

    /** What each Screen rotation choice does, a line each (Settings and a game's page) */
    static String rotationHelp() { return Tx.s(R.string.home_landscape_the_game_window_stays) + "\n" + Tx.s(R.string.home_automatic_the_game_follows_the); }
    /** Settings › On-screen controls look: the defaults of every game without its own (TouchControls.lookRows; the show / hide button is its own row) */
    private void touchLook() {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        TouchControls.lookRows(this, box, null);
        Ui.sheet(this, Tx.s(R.string.settings_touch_look), box).setPositiveButton(Tx.s(R.string.common_done), null).setOnDismissListener(d -> refreshSettings()).show();
    }

    /** Settings › In-game panel look: the panel's own size and text size (PanelLook), the same setting as the panel's General rows. It is the launcher's own panel, not a
     *  game setting, so every game shares it (no per-game value) */
    private void panelLook() {
        String[] what = {Tx.s(R.string.game_size), Tx.s(R.string.game_text_size)};
        new PadFocus.Builder(this).setTitle(Tx.s(R.string.settings_panel_look)).setItems(new String[] {what[0] + ": " + Tx.arr(R.array.arr_panel_look)[Prefs.panelSize(this)],
                what[1] + ": " + Tx.arr(R.array.arr_panel_look)[Prefs.panelText(this)]}, (d, k) ->
                pick(what[k], Tx.arr(R.array.arr_panel_look), k == 0 ? Prefs.panelSize(this) : Prefs.panelText(this), w -> { if (k == 0) Prefs.panelSize(this, w); else Prefs.panelText(this, w); }))
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private int pickerRequest, labelRequest;

    private void refreshPlayerLabel() {
        int request = ++labelRequest;
        String chosen = Prefs.padFirst(this);
        if (chosen.isEmpty()) { oneRow.value(Tx.s(R.string.game_automatic)); return; }
        Background.LOOK.execute(() -> {
            String name = null;
            for (int id : android.view.InputDevice.getDeviceIds()) {
                android.view.InputDevice d = android.view.InputDevice.getDevice(id);
                if (GameActivity.gamepadLike(d) && chosen.equals(d.getDescriptor())) { name = d.getName(); break; }
            }
            String label = name;
            runOnUiThread(() -> {
                if (request == labelRequest && !isFinishing() && !isDestroyed())
                    oneRow.value(label == null ? Tx.s(R.string.settings_player_one_away) : label);
            });
        });
    }
    /**
     * Settings › Player 1 (PadOrder): Automatic or one of the gamepads connected now, kept by the device's descriptor; the same setting as the in-game panel's Player 1.
     * It names a physical device, so every game shares it (no per-game value)
     */
    private void playerOne() {
        int request = ++pickerRequest;
        Background.LOOK.execute(() -> {
            java.util.List<PadOrder.Pad> pads = new java.util.ArrayList<>();
            for (int id : android.view.InputDevice.getDeviceIds()) {
                android.view.InputDevice d = android.view.InputDevice.getDevice(id);
                if (GameActivity.gamepadLike(d)) pads.add(GameActivity.pad(d));
            }
            runOnUiThread(() -> {
                if (request == pickerRequest && resumed && hasWindowFocus() && !isFinishing() && !isDestroyed())
                    showPlayerOne(pads);
            });
        });
    }
    private void showPlayerOne(java.util.List<PadOrder.Pad> pads) {
        String chosen = Prefs.padFirst(this);
        java.util.List<String> names = new java.util.ArrayList<>(), keys = new java.util.ArrayList<>();
        names.add(Tx.s(R.string.game_automatic)); keys.add("");
        for (PadOrder.Pad p : PadOrder.ranked(pads, chosen)) { names.add(p.name); keys.add(p.key); }
        if (!chosen.isEmpty() && !keys.contains(chosen)) { names.add(Tx.s(R.string.settings_player_one_away)); keys.add(chosen); }   // the one chosen, while it is not connected
        pick(Tx.s(R.string.game_player_1), names.toArray(new String[0]), Math.max(0, keys.indexOf(chosen)), w -> Prefs.padFirst(this, keys.get(w)));
    }

    private void pick(String title, String[] items, int cur, java.util.function.IntConsumer set) {
        new PadFocus.Builder(this).setTitle(title).setSingleChoiceItems(items, cur, (d, w) -> { set.accept(w); refreshSettings(); d.dismiss(); }).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }
}
