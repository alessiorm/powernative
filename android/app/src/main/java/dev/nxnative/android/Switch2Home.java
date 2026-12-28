package dev.nxnative.android;

import android.animation.ObjectAnimator;
import android.animation.ValueAnimator;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.Configuration;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ColorFilter;
import android.graphics.Insets;
import android.graphics.LinearGradient;
import android.graphics.Matrix;
import android.graphics.Outline;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.RadialGradient;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.SweepGradient;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.os.BatteryManager;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewOutlineProvider;
import android.view.WindowInsets;
import android.view.animation.DecelerateInterpolator;
import android.view.animation.OvershootInterpolator;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * Nintendo Switch 2 style Home screen for Banana Native, light or dark with the system's night mode:
 * - Landscape: a horizontal row of large tiles; the selected one grows, gets a running glow ring and its title above it, and the row glides along
 * - Portrait: a vertically scrollable grid of two columns
 * - The background takes the selected game's cover colour (a wash that blends over when the selection moves)
 * Loads game art via GameMeta as well as flattened folder icons (icon.jpg/png in updates/<ver>, base, gameDir, packDir).
 */
final class Switch2Home {
    private Switch2Home() {}

    static final int NINTENDO_RED = 0xFFE60012;
    private static final int LETTER_BLUE = 0xFF2896E8;
    private static final int TAG_STATE = 0x52020001;
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final float SCALE = 1.1f;          // the selected tile, landscape
    private static final float SCALE_GRID = 1.05f;    // portrait (two columns leave less room)
    private static final int RING_PAD_DP = 9;         // room around a cover for its ring: halo, ring, gap
    private static final int COVER_MAX_DP = 196;
    private static final int COVER_RADIUS_DP = 16;

    /** The palette of the Home and its game sheet: light (Switch 2 Light) or dark, with the system's night mode */
    static final class Pal {
        final boolean dark;
        final int bg, ink, ink2, title, pill, hair, circle, card, row, ring1, ring2, scrim;
        Pal(boolean dark) {
            this.dark = dark;
            bg = dark ? 0xFF0C0F15 : 0xFFFFFFFF;
            ink = dark ? 0xFFEEF1F6 : 0xFF1F242D;
            ink2 = dark ? 0xFF9AA3B2 : 0xFF667080;
            title = dark ? 0xFFFFFFFF : 0xFF1B7EC2;
            pill = dark ? 0x12FFFFFF : 0xFFF2F3F7;
            hair = dark ? 0x1AFFFFFF : 0x17000000;
            circle = dark ? 0x10FFFFFF : 0xFFFFFFFF;
            card = dark ? 0xFF161A22 : 0xFFFFFFFF;
            row = dark ? 0xFF212733 : 0xFFF2F4F8;
            ring1 = dark ? 0xFF7FE3FF : 0xFF00C2FF;
            ring2 = dark ? 0xFFFFFFFF : 0xFF5A7BFF;
            scrim = dark ? 0x8C000000 : 0x6B0B1220;
        }
    }

    static Pal pal(Context c) {
        return new Pal((c.getResources().getConfiguration().uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES);
    }

    private static final class Slot {
        final Game game;
        final FrameLayout tileFrame;
        final Ui.Action primary;
        final LinearLayout statusRow;
        ImageView cover;
        int color = LETTER_BLUE;   // the cover's colour, for the background wash

        Slot(Game game, FrameLayout tileFrame, Ui.Action primary, LinearLayout statusRow) {
            this.game = game;
            this.tileFrame = tileFrame;
            this.primary = primary;
            this.statusRow = statusRow;
        }
    }

    private static final class State {
        final List<Slot> slots = new ArrayList<>();
        final java.util.HashMap<String, Integer> colors = new java.util.HashMap<>();   // cover colours by game folder: a refresh (new tiles) keeps the wash
        HorizontalScrollView hScroll;
        ScrollView vScroll;
        LinearLayout rail;
        FrameLayout titleBox;
        LinearLayout titleWrap;
        TextView titleBar;
        FrameLayout statusHost;
        TextView dockHint;
        View addTile;              // the "Add game" tile at the end of the row, selected as index slots.size()
        View topBar, dock, footer;
        boolean vertical;
        boolean intro;             // play the entrance on the next populate (a build, not a refresh)
        boolean introPosted;
        int selected = -1;
        String selectedDir;
        int tilePx;                // a tile with its ring room
        FrameLayout host;
        Pal pal;
        Wash wash;
        ValueAnimator washAnim;
        ObjectAnimator scrollAnim;
    }

    private static State stateOf(MainActivity act) {
        Object t = act.getWindow().getDecorView().getTag(TAG_STATE);
        return t instanceof State ? (State) t : null;
    }

    private static State ensureState(MainActivity act) {
        View decor = act.getWindow().getDecorView();
        Object t = decor.getTag(TAG_STATE);
        if (t instanceof State) return (State) t;
        State s = new State();
        decor.setTag(TAG_STATE, s);
        return s;
    }

    static void build(MainActivity act, FrameLayout frame) {
        Switch2GameSheet.close(act);   // a rebuild (rotation, refresh of the page) drops a sheet that was open
        State st = ensureState(act);
        st.host = frame;
        st.slots.clear();
        st.selected = -1;
        st.hScroll = null;
        st.vScroll = null;
        st.addTile = null;
        st.intro = true;
        st.introPosted = false;
        st.pal = pal(act);
        Pal P = st.pal;

        float dp = act.getResources().getDisplayMetrics().density;
        Configuration cfg = act.getResources().getConfiguration();
        boolean landscape = cfg.screenWidthDp >= 600;
        st.vertical = !landscape;

        act.getWindow().setDecorFitsSystemWindows(false);

        LinearLayout root = new LinearLayout(act);
        root.setOrientation(LinearLayout.VERTICAL);
        st.wash = new Wash(P, st.wash != null ? st.wash.color : LETTER_BLUE);
        root.setBackground(st.wash);
        root.setClipChildren(false);
        int padH = Math.round((landscape ? 26 : 16) * dp);
        int padT = Math.round(12 * dp);
        int padB = Math.round(8 * dp);

        st.topBar = topBar(act, P, dp);
        root.addView(st.topBar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        View access = act.makeAccessCard();
        act.setAccessCardView(access);
        LinearLayout.LayoutParams acLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        acLp.topMargin = Math.round(8 * dp);
        root.addView(access, acLp);

        Ondevice.attach(act);   // (v0.3.40: a game being prepared shows its progress on its tile; the card is in the job's sheet)
        if (root.getChildCount() > 2) {
            View last = root.getChildAt(root.getChildCount() - 1);
            if (last != access && last.getLayoutParams() instanceof LinearLayout.LayoutParams) {
                ((LinearLayout.LayoutParams) last.getLayoutParams()).topMargin = Math.round(8 * dp);
            }
        }

        LinearLayout center = new LinearLayout(act);
        center.setOrientation(LinearLayout.VERTICAL);
        center.setClipChildren(false);
        center.setClipToPadding(false);
        root.addView(center, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));

        // The selected game's title, large, above its tile (landscape: it glides along with the tile) with its status pill
        st.titleBox = new FrameLayout(act);
        st.titleWrap = new LinearLayout(act);
        st.titleWrap.setOrientation(LinearLayout.HORIZONTAL);
        st.titleWrap.setGravity(Gravity.CENTER_VERTICAL);
        st.titleWrap.setPadding(Math.round((landscape ? 0 : 4) * dp), Math.round((landscape ? 4 : 8) * dp), 0, Math.round(2 * dp));

        st.titleBar = new TextView(act);
        st.titleBar.setTextColor(P.title);
        st.titleBar.setTextSize(TypedValue.COMPLEX_UNIT_SP, landscape ? 23 : 19);
        st.titleBar.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        st.titleBar.setMaxLines(1);
        st.titleBar.setEllipsize(TextUtils.TruncateAt.END);
        st.titleBar.setMaxWidth(Math.round((cfg.screenWidthDp - (landscape ? 260 : 120)) * dp));
        st.titleWrap.addView(st.titleBar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        st.statusHost = new FrameLayout(act);
        LinearLayout.LayoutParams shLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        shLp.leftMargin = Math.round(12 * dp);
        st.titleWrap.addView(st.statusHost, shLp);
        st.titleBox.addView(st.titleWrap, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        center.addView(st.titleBox, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        st.rail = new LinearLayout(act);
        st.rail.setClipChildren(false);
        st.rail.setClipToPadding(false);

        if (landscape) {
            st.rail.setOrientation(LinearLayout.HORIZONTAL);
            st.rail.setGravity(Gravity.CENTER_VERTICAL);
            st.hScroll = new HorizontalScrollView(act);
            st.hScroll.setHorizontalScrollBarEnabled(false);
            st.hScroll.setOverScrollMode(View.OVER_SCROLL_NEVER);
            st.hScroll.setClipToPadding(false);
            st.hScroll.setClipChildren(false);
            int side = Math.round(22 * dp);
            st.hScroll.setPadding(side, 0, side, 0);
            st.hScroll.addView(st.rail, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.MATCH_PARENT));
            center.addView(st.hScroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
            // The tiles are as large as the row's height allows (up to 196 dp covers), with room for the selected one to grow
            st.hScroll.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
                int h = b - t;
                if (h <= 0 || h == ob - ot) return;
                int fit = tileFor(h, dp);
                if (fit != st.tilePx) { st.tilePx = fit; v.post(() -> { sizeTiles(st); recenter(st); }); }
            });
        } else {
            st.rail.setOrientation(LinearLayout.VERTICAL);
            st.rail.setGravity(Gravity.CENTER_HORIZONTAL);
            st.vScroll = new ScrollView(act);
            st.vScroll.setVerticalScrollBarEnabled(false);
            st.vScroll.setClipToPadding(false);
            st.vScroll.setClipChildren(false);
            st.vScroll.setPadding(0, Math.round(10 * dp), 0, Math.round(14 * dp));
            st.vScroll.addView(st.rail, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            center.addView(st.vScroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        }

        // The round system dock, centred
        LinearLayout dockArea = new LinearLayout(act);
        dockArea.setOrientation(LinearLayout.VERTICAL);
        dockArea.setGravity(Gravity.CENTER_HORIZONTAL);
        dockArea.setClipChildren(false);
        LinearLayout.LayoutParams daLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        daLp.topMargin = Math.round(4 * dp);
        st.dock = systemDock(act, st, P, dp, landscape);
        dockArea.addView(st.dock, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        st.dockHint = new TextView(act);
        st.dockHint.setTextColor(P.ink2);
        st.dockHint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        st.dockHint.setTypeface(Typeface.create(Typeface.SANS_SERIF, 600, false));
        st.dockHint.setGravity(Gravity.CENTER);
        st.dockHint.setVisibility(landscape ? View.INVISIBLE : View.GONE);
        LinearLayout.LayoutParams dhLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        dhLp.topMargin = Math.round(3 * dp);
        dockArea.addView(st.dockHint, dhLp);
        center.addView(dockArea, daLp);

        st.footer = footerBar(act, st, P, dp);
        root.addView(st.footer, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        root.setPadding(padH, padT, padH, padB);
        root.setOnApplyWindowInsetsListener((v, in) -> {
            Insets i = in.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            root.setPadding(padH + i.left, padT + i.top, padH + i.right, padB + i.bottom);
            return in;
        });
        frame.addView(root, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        frame.requestApplyInsets();

        // First guess for the tile size until the row is laid out (top bar, title, dock and footer take about 250 dp)
        st.tilePx = landscape ? tileFor(Math.round((cfg.screenHeightDp - 250) * dp), dp)
                : Math.round(Math.max(100 + 2 * RING_PAD_DP, Math.min(COVER_MAX_DP + 2 * RING_PAD_DP, (cfg.screenWidthDp - 32) / 2f)) * dp);

        populate(act, st);
    }

    /** The tile (with its ring room) for a row of height h: the selected one, grown, still fits */
    private static int tileFor(int h, float dp) {
        int max = Math.round((COVER_MAX_DP + 2 * RING_PAD_DP) * dp);
        int min = Math.round((120 + 2 * RING_PAD_DP) * dp);
        return Math.max(min, Math.min(max, Math.round(h / (SCALE + 0.03f))));
    }

    private static void sizeTiles(State st) {
        for (Slot s : st.slots) setSize(s.tileFrame, st.tilePx);
        if (st.addTile != null) setSize(st.addTile, st.tilePx);
    }

    private static void setSize(View v, int px) {
        ViewGroup.LayoutParams lp = v.getLayoutParams();
        if (lp == null || (lp.width == px && lp.height == px)) return;
        lp.width = px;
        lp.height = px;
        v.setLayoutParams(lp);
    }

    static void refresh(MainActivity act) {
        State st = stateOf(act);
        if (st == null || st.rail == null || !st.rail.isAttachedToWindow()) return;
        populate(act, st);
    }

    private static void populate(MainActivity act, State st) {
        float dp = act.getResources().getDisplayMetrics().density;
        boolean landscape = !st.vertical;
        Pal P = st.pal;
        st.slots.clear();
        st.rail.removeAllViews();
        st.statusHost.removeAllViews();
        st.selected = -1;
        st.addTile = null;

        List<Game> games = act.homeGames();
        if (games.isEmpty() && !Ondevice.showing()) {
            st.titleBar.setText(Tx.s(R.string.home_add_game));
            View emptyTile = buildEmptyTile(act, P, dp, landscape);
            st.rail.addView(emptyTile);
            if (!emptyTile.isInTouchMode()) emptyTile.requestFocus();
            playIntro(st, dp);
            return;
        }

        int gapPx = Math.round((landscape ? 6 : 0) * dp);   // the tiles' ring room already leaves 18 dp between covers

        View pc = null;   // (v0.3.40: no Home card for a job any more, Ondevice.attach)
        if (pc != null && pc.getParent() instanceof ViewGroup) ((ViewGroup) pc.getParent()).removeView(pc);
        boolean pcPlaced = false;
        if (pc != null) {
            for (Game g : games) pcPlaced |= Ondevice.shows(g);
            if (!pcPlaced) st.rail.addView(pc, pcParams(landscape, st.tilePx, gapPx, dp));
        }

        int targetIdx = 0;
        LinearLayout currentRow = null;
        int cell = 0;
        for (int i = 0; i < games.size(); i++) {
            Game g = games.get(i);
            if (pc != null && Ondevice.shows(g)) {
                st.rail.addView(pc, pcParams(landscape, st.tilePx, gapPx, dp));
                pc = null;
                continue;
            }
            int idx = st.slots.size();
            if (g.gameDir.equals(st.selectedDir)) targetIdx = idx;
            Slot s = createSlot(act, st, g, idx, dp);
            st.slots.add(s);
            st.statusHost.addView(s.statusRow, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            currentRow = place(act, st, s.tileFrame, cell++, currentRow, gapPx, landscape);
        }

        st.addTile = addTile(act, st, P, dp);
        place(act, st, st.addTile, cell, currentRow, gapPx, landscape);

        final int init = st.slots.isEmpty() ? 0 : Math.min(targetIdx, st.slots.size() - 1);
        select(act, st, init, dp, false);
        st.rail.post(() -> {
            View t = tileAt(st, init);
            if (t == null) return;
            centerTile(st, t, false);
            if (!t.isInTouchMode() && act.getCurrentFocus() == null) t.requestFocus();
        });
        playIntro(st, dp);
    }

    private static LinearLayout.LayoutParams pcParams(boolean landscape, int tilePx, int gapPx, float dp) {
        LinearLayout.LayoutParams lp = landscape
                ? new LinearLayout.LayoutParams(Math.round(tilePx * 1.45f), ViewGroup.LayoutParams.WRAP_CONTENT)
                : new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        if (landscape) lp.rightMargin = gapPx + Math.round(RING_PAD_DP * dp);
        else lp.bottomMargin = Math.round(12 * dp);
        return lp;
    }

    /** Puts a tile into the row (landscape) or the next cell of the two-column grid (portrait); returns the grid row in use */
    private static LinearLayout place(MainActivity act, State st, View tile, int cell, LinearLayout currentRow, int gapPx, boolean landscape) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(st.tilePx, st.tilePx);
        if (landscape) {
            if (st.rail.getChildCount() > 0) lp.leftMargin = gapPx;
            st.rail.addView(tile, lp);
            return currentRow;
        }
        if (cell % 2 == 0 || currentRow == null) {
            currentRow = new LinearLayout(act);
            currentRow.setOrientation(LinearLayout.HORIZONTAL);
            currentRow.setGravity(Gravity.CENTER_HORIZONTAL);
            currentRow.setClipChildren(false);
            currentRow.setClipToPadding(false);
            st.rail.addView(currentRow, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }
        currentRow.addView(tile, lp);
        return currentRow;
    }

    private static FrameLayout tileFrame(MainActivity act, float dp) {
        FrameLayout frame = new FrameLayout(act);
        int pad = Math.round(RING_PAD_DP * dp);
        frame.setPadding(pad, pad, pad, pad);
        frame.setFocusable(true);
        frame.setFocusableInTouchMode(false);
        frame.setDefaultFocusHighlightEnabled(false);
        frame.setClickable(true);
        frame.setClipChildren(false);
        frame.setClipToPadding(false);
        return frame;
    }

    private static Slot createSlot(MainActivity act, State st, Game g, int idx, float dp) {
        Pal P = st.pal;
        FrameLayout frame = tileFrame(act, dp);
        frame.setContentDescription(g.name);

        float radius = COVER_RADIUS_DP * dp;
        TextView letterTile = Ui.tile(act, g.name, Math.round(st.tilePx / dp) - 2 * RING_PAD_DP);
        letterTile.setBackground(round(LETTER_BLUE, radius, 0, 0));
        letterTile.setTextColor(Color.WHITE);
        frame.addView(letterTile, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        ImageView cover = new ImageView(act);
        cover.setScaleType(ImageView.ScaleType.CENTER_CROP);
        cover.setVisibility(View.GONE);
        cover.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        cover.setOutlineProvider(new ViewOutlineProvider() {
            @Override public void getOutline(View v, Outline o) { o.setRoundRect(0, 0, v.getWidth(), v.getHeight(), radius); }
        });
        cover.setClipToOutline(true);
        frame.addView(cover, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        // Compact status badge (kept attached in statusHost so MainActivity.check/updateTick update safely)
        LinearLayout statusRow = new LinearLayout(act);
        statusRow.setOrientation(LinearLayout.HORIZONTAL);
        statusRow.setGravity(Gravity.CENTER_VERTICAL);
        statusRow.setVisibility(View.GONE);
        statusRow.setBackground(round(P.pill, 999f * dp, P.hair, Math.max(1, Math.round(dp))));
        statusRow.setPadding(Math.round(10 * dp), Math.round(3 * dp), Math.round(10 * dp), Math.round(3 * dp));

        boolean other = Profile.of(g.titleId) == null;
        TextView status = Ui.status(act, other ? Tx.s(R.string.common_not_in_this_app_version) : Tx.s(R.string.home_checking), other ? R.color.bn_danger : R.color.bn_text_2);
        status.setTextSize(12);
        statusRow.addView(status, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        Ui.Action play = Ui.action(act, 0, "OK", Ui.Kind.PRIMARY, v -> act.launch(g));
        if (other) {
            play.setEnabled(false);
            TextView why = Ui.warnChip(act, Tx.s(R.string.home_why), Tx.s(R.string.common_not_in_this_app_version), Profile.missing(g.titleId, g.name));
            LinearLayout.LayoutParams wl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            wl.leftMargin = Math.round(6 * dp);
            statusRow.addView(why, wl);
        } else {
            act.checkCard(g, status, play, statusRow);
        }

        Slot slot = new Slot(g, frame, play, statusRow);
        slot.cover = cover;
        Integer known = st.colors.get(g.gameDir);
        if (known != null) slot.color = known;
        loadTileIcon(act, g, letterTile, cover, bmp -> {
            slot.color = coverColor(bmp, slot.color);
            st.colors.put(g.gameDir, slot.color);
            if (st.selected >= 0 && st.selected < st.slots.size() && st.slots.get(st.selected) == slot) washTo(st, slot.color, true);
        });

        frame.setOnFocusChangeListener((v, has) -> {
            if (has) select(act, st, idx, dp, true);
        });
        frame.setOnClickListener(v -> {
            if (st.selected != idx && frame.isInTouchMode()) select(act, st, idx, dp, true);
            else openSheet(act, st, idx);
        });
        frame.setOnLongClickListener(v -> { select(act, st, idx, dp, true); openSheet(act, st, idx); return true; });
        return slot;
    }

    /** The "Add game" tile at the end of the row (index slots.size() for selection) */
    private static View addTile(MainActivity act, State st, Pal P, float dp) {
        FrameLayout frame = tileFrame(act, dp);
        frame.setContentDescription(Tx.s(R.string.home_add_game));
        LinearLayout inner = new LinearLayout(act);
        inner.setOrientation(LinearLayout.VERTICAL);
        inner.setGravity(Gravity.CENTER);
        inner.setBackground(round(P.pill, COVER_RADIUS_DP * dp, P.hair, Math.max(2, Math.round(2 * dp))));
        inner.addView(plusCircle(act, dp), new LinearLayout.LayoutParams(Math.round(52 * dp), Math.round(52 * dp)));
        TextView t = new TextView(act);
        t.setText(Tx.s(R.string.home_add_game));
        t.setTextColor(P.ink);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        t.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        LinearLayout.LayoutParams tl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        tl.topMargin = Math.round(12 * dp);
        inner.addView(t, tl);
        frame.addView(inner, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        int idx = st.slots.size();
        frame.setOnFocusChangeListener((v, has) -> { if (has) select(act, st, idx, dp, true); });
        frame.setOnClickListener(v -> {
            if (st.selected != idx && frame.isInTouchMode()) select(act, st, idx, dp, true);
            else act.addGame();
        });
        return frame;
    }

    private static ImageView plusCircle(Context act, float dp) {
        ImageView plus = new ImageView(act);
        plus.setImageDrawable(Switch2Icons.of(Switch2Icons.PLUS, Color.WHITE));
        plus.setBackground(round(NINTENDO_RED, 999f * dp, 0, 0));
        int ip = Math.round(13 * dp);
        plus.setPadding(ip, ip, ip, ip);
        return plus;
    }

    /** The game sheet for a tile (Switch2GameSheet): its primary action, status line and cover go with it */
    private static void openSheet(MainActivity act, State st, int idx) {
        if (st.host == null || idx < 0 || idx >= st.slots.size()) return;
        Slot s = st.slots.get(idx);
        CharSequence status = null;
        for (int i = 0; i < s.statusRow.getChildCount(); i++) {
            View c = s.statusRow.getChildAt(i);
            if (c instanceof TextView && !c.isClickable()) { status = ((TextView) c).getText(); break; }
        }
        Drawable cover = s.cover != null && s.cover.getVisibility() == View.VISIBLE ? s.cover.getDrawable() : null;
        Switch2GameSheet.show(act, st.host, s.game, s.primary, status, cover, s.tileFrame, st.pal);
    }

    interface OnIcon { void got(Bitmap b); }

    private static void loadTileIcon(MainActivity act, Game g, TextView letterTile, ImageView cover, OnIcon onIcon) {
        final File gameDir = new File(g.gameDir);
        GameMeta.load(act, g, m -> {
            if (m != null && m.icon != null) {
                showCover(cover, letterTile, m.icon);
                onIcon.got(m.icon);
            }
        });
        // Fallback for dumps whose icon sits directly in updates/<ver>/icon.jpg or gameDir/packDir
        new Thread(() -> {
            Bitmap bmp = findFallbackIcon(gameDir, g.packDir == null ? null : new File(g.packDir));
            if (bmp == null) return;
            MAIN.post(() -> {
                // no isAttachedToWindow check: on a cold start the tiles are built before the window attaches, and the icon was dropped until a rotation rebuilt them
                if (cover.getVisibility() != View.VISIBLE) {
                    showCover(cover, letterTile, bmp);
                    onIcon.got(bmp);
                }
            });
        }, "nx-s2-icon").start();
    }

    private static void showCover(ImageView cover, TextView letterTile, Bitmap bmp) {
        cover.setImageBitmap(bmp);
        cover.setVisibility(View.VISIBLE);
        letterTile.setVisibility(View.INVISIBLE);
    }

    private static Bitmap findFallbackIcon(File gameDir, File packDir) {
        List<File> dirs = new ArrayList<>();
        File updates = new File(gameDir, "updates");
        File[] verDirs = updates.listFiles(f -> f.isDirectory() && f.getName().matches("\\d{1,18}"));
        if (verDirs != null && verDirs.length > 0) {
            Arrays.sort(verDirs, (a, b) -> Long.compare(Long.parseLong(b.getName()), Long.parseLong(a.getName())));
            dirs.addAll(Arrays.asList(verDirs));
        }
        dirs.add(new File(gameDir, "base"));
        dirs.add(gameDir);
        if (packDir != null) dirs.add(packDir);
        for (File d : dirs) {
            for (String name : new String[] {"icon.jpg", "icon.png", "cover.jpg", "cover.png"}) {
                File f = new File(d, name);
                if (f.isFile()) {
                    Bitmap b = BitmapFactory.decodeFile(f.getPath());
                    if (b != null) return b;
                }
            }
            File[] dats = d.listFiles((dir, n) -> n.startsWith("icon_") && n.endsWith(".dat"));
            if (dats != null && dats.length > 0) {
                Arrays.sort(dats);
                Bitmap b = BitmapFactory.decodeFile(dats[0].getPath());
                if (b != null) return b;
            }
        }
        return null;
    }

    /** The cover's main colour: its pixels averaged by how colourful they are, then kept in a range that reads as a background tint */
    static int coverColor(Bitmap b, int fallback) {
        try {
            if (b.getConfig() == Bitmap.Config.HARDWARE) b = b.copy(Bitmap.Config.ARGB_8888, false);
            Bitmap s = Bitmap.createScaledBitmap(b, 16, 16, true);
            float[] hsv = new float[3];
            double r = 0, g = 0, bl = 0, w = 0;
            for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
                int px = s.getPixel(x, y);
                Color.colorToHSV(px, hsv);
                double wt = 0.04 + hsv[1] * hsv[2] * hsv[2];
                r += wt * Color.red(px); g += wt * Color.green(px); bl += wt * Color.blue(px); w += wt;
            }
            if (w <= 0) return fallback;
            Color.colorToHSV(Color.rgb((int) (r / w), (int) (g / w), (int) (bl / w)), hsv);
            hsv[1] = Math.min(0.9f, Math.max(hsv[1], 0.3f));
            hsv[2] = Math.min(0.85f, Math.max(hsv[2], 0.45f));
            return Color.HSVToColor(hsv);
        } catch (RuntimeException e) {
            return fallback;
        }
    }

    private static int count(State st) { return st.slots.size() + (st.addTile != null ? 1 : 0); }

    private static View tileAt(State st, int i) {
        if (i >= 0 && i < st.slots.size()) return st.slots.get(i).tileFrame;
        return i == st.slots.size() ? st.addTile : null;
    }

    private static void select(MainActivity act, State st, int idx, float dp, boolean animate) {
        if (idx < 0 || idx >= count(st)) return;
        boolean anim = animate && ValueAnimator.areAnimatorsEnabled();
        float grow = st.vertical ? SCALE_GRID : SCALE;
        float dim = st.pal.dark ? 0.62f : 1f;   // dark: the other tiles step back
        if (st.selected >= 0 && st.selected != idx) {
            View prev = tileAt(st, st.selected);
            if (prev != null) {
                prev.setBackground(null);
                prev.setZ(0);
                scaleTo(prev, 1f, dim, anim);
            }
        }
        boolean changed = st.selected != idx;
        st.selected = idx;
        View cur = tileAt(st, idx);
        Slot slot = idx < st.slots.size() ? st.slots.get(idx) : null;
        if (slot != null) st.selectedDir = slot.game.gameDir;
        cur.setBackground(new Ring(st.pal, dp));
        cur.setZ(2 * dp);
        scaleTo(cur, grow, 1f, anim);
        if (!anim) for (int i = 0; i < count(st); i++) if (i != idx) tileAt(st, i).setAlpha(dim);
        washTo(st, slot != null ? slot.color : 0xFF7B8494, anim);
        setTitle(st, slot, anim && changed);
        centerTile(st, cur, anim);
    }

    private static void scaleTo(View v, float s, float alpha, boolean anim) {
        v.animate().cancel();
        if (!anim) { v.setScaleX(s); v.setScaleY(s); v.setAlpha(alpha); return; }
        v.animate().scaleX(s).scaleY(s).alpha(alpha).setStartDelay(0).setDuration(280).setInterpolator(new OvershootInterpolator(s > 1f ? 2.2f : 0f)).start();
    }

    private static void washTo(State st, int color, boolean anim) {
        if (st.wash == null) return;
        if (st.washAnim != null) st.washAnim.cancel();
        if (!anim) { st.wash.setColor(color); return; }
        st.washAnim = ValueAnimator.ofArgb(st.wash.color, color);
        st.washAnim.setDuration(420);
        st.washAnim.addUpdateListener(a -> st.wash.setColor((Integer) a.getAnimatedValue()));
        st.washAnim.start();
    }

    /** The title and status pill of the selection: they fade out, change, and come back in with a small rise */
    private static void setTitle(State st, Slot slot, boolean anim) {
        Runnable apply = () -> {
            st.titleBar.setText(slot != null ? slot.game.name : Tx.s(R.string.home_add_game));
            for (Slot s : st.slots) s.statusRow.setVisibility(s == slot ? View.VISIBLE : View.GONE);
            st.titleWrap.post(() -> moveTitle(st, true));
        };
        if (!anim) { st.titleWrap.animate().cancel(); apply.run(); st.titleWrap.setAlpha(1f); st.titleWrap.setTranslationY(0); return; }
        st.titleWrap.animate().alpha(0f).setStartDelay(0).setDuration(90).setInterpolator(null).withEndAction(() -> {
            apply.run();
            st.titleWrap.setTranslationY(6 * st.titleWrap.getResources().getDisplayMetrics().density);
            st.titleWrap.animate().alpha(1f).translationY(0).setDuration(220).setInterpolator(new DecelerateInterpolator(1.6f)).start();
        }).start();
    }

    /** Landscape: the scroll position that centres a tile, clamped to the row */
    private static int scrollFor(State st, View tile) {
        int cw = st.hScroll.getWidth() - st.hScroll.getPaddingLeft() - st.hScroll.getPaddingRight();
        int max = Math.max(0, st.rail.getWidth() - cw);
        return Math.max(0, Math.min(max, tile.getLeft() - (cw - tile.getWidth()) / 2));
    }

    /** Landscape: the title sits over the selected cover's left edge (as the cover is drawn, grown) and glides with it */
    private static void moveTitle(State st, boolean smooth) {
        if (st.hScroll == null || st.titleBox == null) return;
        View tile = tileAt(st, st.selected);
        if (tile == null || tile.getWidth() <= 0) return;
        float dp = tile.getResources().getDisplayMetrics().density;
        float ringPad = RING_PAD_DP * dp;
        float x = st.hScroll.getPaddingLeft() + tile.getLeft() - scrollFor(st, tile) + ringPad - (tile.getWidth() / 2f - ringPad) * (SCALE - 1f);
        x = Math.max(0, Math.min(x, st.titleBox.getWidth() - st.titleWrap.getWidth()));
        if (smooth && ValueAnimator.areAnimatorsEnabled()) st.titleWrap.animate().translationX(x).setDuration(380).setInterpolator(new DecelerateInterpolator(1.6f)).start();
        else st.titleWrap.setTranslationX(x);
    }

    private static void centerTile(State st, View tile, boolean smooth) {
        if (tile == null) return;
        Runnable run = () -> {
            if (st.hScroll != null) {
                if (st.hScroll.getWidth() <= 0 || tile.getWidth() <= 0) return;
                int x = scrollFor(st, tile);
                if (st.scrollAnim != null) st.scrollAnim.cancel();
                if (smooth) {
                    st.scrollAnim = ObjectAnimator.ofInt(st.hScroll, "scrollX", x).setDuration(380);
                    st.scrollAnim.setInterpolator(new DecelerateInterpolator(1.6f));
                    st.scrollAnim.start();
                } else st.hScroll.scrollTo(x, 0);
                moveTitle(st, smooth);
            } else if (st.vScroll != null) {
                Rect r = new Rect(0, 0, tile.getWidth(), tile.getHeight());
                tile.requestRectangleOnScreen(r, !smooth);
            }
        };
        if (tile.getWidth() > 0) run.run();
        else tile.post(run);
    }

    private static void recenter(State st) {
        View t = tileAt(st, st.selected);
        if (t != null) t.post(() -> centerTile(st, t, false));
    }

    /**
     * The entrance after a build: top bar, title, then the tiles one after another, the dock and the footer. Posted, because
     * MainActivity.build refreshes the Home right after building it, which makes the tiles anew: the entrance plays on those
     */
    private static void playIntro(State st, float dp) {
        if (!st.intro || st.introPosted) return;
        st.introPosted = true;
        st.rail.post(() -> {
            st.introPosted = false;
            st.intro = false;
            if (ValueAnimator.areAnimatorsEnabled()) entrance(st, dp);
        });
    }

    private static void entrance(State st, float dp) {
        DecelerateInterpolator ease = new DecelerateInterpolator(1.6f);
        rise(st.topBar, 0, -8 * dp, 300, ease);
        rise(st.titleBox, 120, 0, 300, ease);
        int n = 0;
        for (int i = 0; i < st.rail.getChildCount(); i++) {
            View c = st.rail.getChildAt(i);
            if (c instanceof LinearLayout && st.vertical) {   // a grid row: its cells
                for (int j = 0; j < ((LinearLayout) c).getChildCount(); j++) rise(((LinearLayout) c).getChildAt(j), 60 + 55 * n++, 28 * dp, 420, new OvershootInterpolator(1.2f));
            } else rise(c, 60 + 55 * n++, 28 * dp, 420, new OvershootInterpolator(1.2f));
        }
        rise(st.dock, 300, 14 * dp, 360, ease);
        rise(st.footer, 380, 0, 300, ease);
    }

    private static void rise(View v, long delay, float fromY, long dur, android.animation.TimeInterpolator in) {
        if (v == null) return;
        float a = v.getAlpha();
        v.setAlpha(0f);
        v.setTranslationY(fromY);
        v.animate().alpha(a).translationY(0).setStartDelay(delay).setDuration(dur).setInterpolator(in).withEndAction(() -> v.animate().setStartDelay(0)).start();
    }

    private static View buildEmptyTile(MainActivity act, Pal P, float dp, boolean landscape) {
        LinearLayout card = new LinearLayout(act);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setGravity(Gravity.CENTER);
        card.setFocusable(true);
        card.setDefaultFocusHighlightEnabled(false);
        card.setClickable(true);
        card.setBackground(new Ring(P, dp));
        int pad = Math.round(26 * dp);
        card.setPadding(pad, pad, pad, pad);
        card.setMinimumWidth(Math.round((landscape ? 260 : 220) * dp));

        card.addView(plusCircle(act, dp), new LinearLayout.LayoutParams(Math.round(52 * dp), Math.round(52 * dp)));

        TextView h = new TextView(act);
        h.setText(Tx.s(R.string.home_add_game));
        h.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        h.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        h.setTextColor(P.ink);
        LinearLayout.LayoutParams hl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hl.topMargin = Math.round(10 * dp);
        card.addView(h, hl);

        card.setOnClickListener(v -> act.addGame());
        return card;
    }

    private static View topBar(MainActivity act, Pal P, float dp) {
        LinearLayout bar = new LinearLayout(act);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);

        String userName = activeUserName(act);
        TextView avatar = new TextView(act);
        avatar.setText(userName.isEmpty() ? "P" : userName.substring(0, 1).toUpperCase(Locale.ROOT));
        avatar.setGravity(Gravity.CENTER);
        avatar.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        avatar.setTypeface(Typeface.create(Typeface.SANS_SERIF, 800, false));
        avatar.setTextColor(Color.WHITE);
        avatar.setBackground(round(NINTENDO_RED, 999f * dp, 0x24000000, Math.max(1, Math.round(dp))));
        avatar.setFocusable(true);
        avatar.setDefaultFocusHighlightEnabled(false);
        avatar.setClickable(true);
        avatar.setContentDescription(Tx.s(R.string.common_users) + ": " + userName);
        avatar.setOnClickListener(v -> act.openUsersPage());   // (v0.3.40: the players' page, UsersUi.build; Home is built again on Back)
        avatar.setOnFocusChangeListener((v, has) -> {
            v.animate().scaleX(has ? 1.12f : 1f).scaleY(has ? 1.12f : 1f).setStartDelay(0).setDuration(200).setInterpolator(new OvershootInterpolator(2f)).start();
            v.setBackground(round(NINTENDO_RED, 999f * dp, has ? P.ring1 : 0x24000000, has ? Math.max(2, Math.round(2.5f * dp)) : Math.max(1, Math.round(dp))));
        });
        int av = Math.round(34 * dp);
        bar.addView(avatar, new LinearLayout.LayoutParams(av, av));

        bar.addView(new View(act), new LinearLayout.LayoutParams(0, 1, 1f));

        TextView sysInfo = new TextView(act);
        sysInfo.setText(statusClockAndBattery(act));
        sysInfo.setTextColor(P.ink);
        sysInfo.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        sysInfo.setTypeface(Typeface.create(Typeface.SANS_SERIF, 600, false));
        sysInfo.setFontFeatureSettings("tnum");
        bar.addView(sysInfo, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        return bar;
    }

    private static View systemDock(MainActivity act, State st, Pal P, float dp, boolean landscape) {
        LinearLayout dock = new LinearLayout(act);
        dock.setOrientation(LinearLayout.HORIZONTAL);
        dock.setGravity(Gravity.CENTER);
        dock.setClipChildren(false);
        dock.setBackground(round(P.pill, 999f * dp, 0, 0));
        int ph = Math.round((landscape ? 14 : 10) * dp);
        int pv = Math.round(6 * dp);
        dock.setPadding(ph, pv, ph, pv);

        int gap = Math.round((landscape ? 12 : 7) * dp);
        boolean d = P.dark;
        dock.addView(dockCircle(act, st, P, Switch2Icons.PLUS, Tx.s(R.string.home_add_game), NINTENDO_RED, Color.WHITE, dp, act::addGame));
        dock.addView(spacer(act, gap));
        dock.addView(dockCircle(act, st, P, Switch2Icons.FOLDER, Tx.s(R.string.common_folders), P.circle, d ? 0xFFFFB648 : 0xFFE08600, dp, () -> Folders.dialog(act)));
        dock.addView(spacer(act, gap));
        dock.addView(dockCircle(act, st, P, Switch2Icons.CHIP, Tx.s(R.string.common_gpu_driver), P.circle, d ? 0xFF4FD18F : 0xFF198754, dp, () -> GpuDriver.dialog(act, MainActivity.REQ_DRIVER)));
        dock.addView(spacer(act, gap));
        dock.addView(dockCircle(act, st, P, Switch2Icons.PERSON, Tx.s(R.string.common_users), P.circle, d ? 0xFF6CC3FF : 0xFF1B7EC2, dp, () -> act.openUsersPage()));
        dock.addView(spacer(act, gap));
        dock.addView(dockCircle(act, st, P, Switch2Icons.STORAGE, Tx.s(R.string.settings_storage), P.circle, d ? 0xFF4FD6E3 : 0xFF0097A7, dp, () -> StorageUi.dialog(act)));
        dock.addView(spacer(act, gap));
        dock.addView(dockCircle(act, st, P, Switch2Icons.GEAR, Tx.s(R.string.home_settings), P.circle, d ? 0xFFC5CCD8 : 0xFF667080, dp, act::openSettingsPage));

        return dock;
    }

    private static View spacer(MainActivity act, int px) {
        View v = new View(act);
        v.setLayoutParams(new LinearLayout.LayoutParams(px, 1));
        return v;
    }

    private static View dockCircle(MainActivity act, State st, Pal P, int icon, String label, int bg, int fg, float dp, Runnable onClick) {
        ImageView c = new ImageView(act);
        c.setImageDrawable(Switch2Icons.of(icon, fg));
        int ip = Math.round(10.5f * dp);
        c.setPadding(ip, ip, ip, ip);
        c.setFocusable(true);
        c.setDefaultFocusHighlightEnabled(false);
        c.setClickable(true);
        c.setContentDescription(label);
        boolean red = bg == NINTENDO_RED;
        int hairPx = Math.max(1, Math.round(dp));
        c.setBackground(round(bg, 999f * dp, red ? 0 : P.hair, red ? 0 : hairPx));
        int sz = Math.round(42 * dp);
        c.setLayoutParams(new LinearLayout.LayoutParams(sz, sz));
        c.setOnClickListener(v -> onClick.run());
        c.setOnFocusChangeListener((v, has) -> {
            v.animate().scaleX(has ? 1.14f : 1f).scaleY(has ? 1.14f : 1f).setStartDelay(0).setDuration(220).setInterpolator(new OvershootInterpolator(2.2f)).start();
            v.setBackground(round(bg, 999f * dp, has ? P.ring1 : (red ? 0 : P.hair), has ? Math.max(2, Math.round(3f * dp)) : (red ? 0 : hairPx)));
            if (st.dockHint != null) {
                st.dockHint.setText(has ? label : "");
                st.dockHint.setVisibility(has ? View.VISIBLE : (st.vertical ? View.GONE : View.INVISIBLE));
            }
        });
        return c;
    }

    private static View footerBar(MainActivity act, State st, Pal P, float dp) {
        LinearLayout wrap = new LinearLayout(act);
        wrap.setOrientation(LinearLayout.VERTICAL);

        View divider = new View(act);
        divider.setBackgroundColor(P.hair);
        wrap.addView(divider, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Math.max(1, Math.round(dp))));

        LinearLayout row = new LinearLayout(act);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(Math.round(4 * dp), Math.round(8 * dp), Math.round(4 * dp), 0);

        View handheld = new View(act) {
            final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            final RectF r = new RectF();
            @Override protected void onDraw(Canvas c) {
                float s = dp;
                p.setColor(P.ink);
                p.setStyle(Paint.Style.STROKE);
                p.setStrokeWidth(Math.max(1.5f, 1.5f * s));
                r.set(4 * s, 3 * s, getWidth() - 4 * s, getHeight() - 3 * s);
                c.drawRoundRect(r, 3 * s, 3 * s, p);
                c.drawLine(9 * s, r.top, 9 * s, r.bottom, p);
                c.drawLine(getWidth() - 9 * s, r.top, getWidth() - 9 * s, r.bottom, p);
            }
        };
        row.addView(handheld, new LinearLayout.LayoutParams(Math.round(30 * dp), Math.round(18 * dp)));

        TextView tag = new TextView(act);
        tag.setText(Prefs.buildId());
        tag.setTextColor(P.ink2);
        tag.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        tag.setMaxLines(1);
        tag.setEllipsize(TextUtils.TruncateAt.END);
        LinearLayout.LayoutParams tgLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        tgLp.leftMargin = Math.round(8 * dp);
        row.addView(tag, tgLp);

        View optPrompt = promptChip(act, P, "X / +", Tx.s(R.string.home_options), dp, () -> {
            if (st.selected >= 0 && st.selected < st.slots.size()) act.manageGame(st.slots.get(st.selected).game);
        });
        row.addView(optPrompt);

        View okPrompt = promptChip(act, P, "A", "OK", dp, () -> {
            if (st.addTile != null && st.selected == st.slots.size()) act.addGame();
            else if (st.selected >= 0 && st.selected < st.slots.size()) openSheet(act, st, st.selected);
        });
        LinearLayout.LayoutParams okLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        okLp.leftMargin = Math.round(14 * dp);
        row.addView(okPrompt, okLp);

        wrap.addView(row, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return wrap;
    }

    static View promptChip(Context act, Pal P, String badge, String label, float dp, Runnable onClick) {
        LinearLayout item = new LinearLayout(act);
        item.setOrientation(LinearLayout.HORIZONTAL);
        item.setGravity(Gravity.CENTER_VERTICAL);
        item.setFocusable(false);
        item.setPadding(Math.round(4 * dp), Math.round(2 * dp), Math.round(4 * dp), Math.round(2 * dp));
        if (onClick != null) { item.setClickable(true); item.setOnClickListener(v -> onClick.run()); }

        TextView b = new TextView(act);
        b.setText(badge);
        b.setTextColor(P.bg);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        b.setTypeface(Typeface.create(Typeface.SANS_SERIF, 800, false));
        b.setGravity(Gravity.CENTER);
        b.setBackground(round(P.ink, 999f * dp, 0, 0));
        int h = Math.round(18 * dp);
        int hp = Math.round(6 * dp);
        b.setPadding(hp, 0, hp, 0);
        b.setMinimumWidth(h);
        item.addView(b, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, h));

        TextView l = new TextView(act);
        l.setText(label);
        l.setTextColor(P.ink);
        l.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        l.setTypeface(Typeface.create(Typeface.SANS_SERIF, 600, false));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.leftMargin = Math.round(6 * dp);
        item.addView(l, lp);
        return item;
    }

    static boolean onKey(MainActivity act, KeyEvent e) {
        if (!Prefs.switch2Ui(act) || act.isOnSubpage()) return false;
        int k = e.getKeyCode();
        if (Switch2GameSheet.isOpen(act)) {   // the sheet: B closes it, Home's shortcuts wait; the D-pad and A move and press in it
            if (PadFocus.isBack(k)) { if (e.getAction() == KeyEvent.ACTION_UP) Switch2GameSheet.close(act); return true; }
            return k == KeyEvent.KEYCODE_BUTTON_X || k == KeyEvent.KEYCODE_BUTTON_Y || k == KeyEvent.KEYCODE_BUTTON_START
                    || k == KeyEvent.KEYCODE_MENU || k == KeyEvent.KEYCODE_BUTTON_L1 || k == KeyEvent.KEYCODE_BUTTON_R1;
        }
        if (k != KeyEvent.KEYCODE_BUTTON_X && k != KeyEvent.KEYCODE_BUTTON_Y
                && k != KeyEvent.KEYCODE_BUTTON_START && k != KeyEvent.KEYCODE_MENU
                && k != KeyEvent.KEYCODE_BUTTON_L1 && k != KeyEvent.KEYCODE_BUTTON_R1) {
            return false;
        }
        if (e.getAction() != KeyEvent.ACTION_DOWN || e.getRepeatCount() != 0) return true;
        State st = stateOf(act);
        if (k == KeyEvent.KEYCODE_BUTTON_Y) { act.addGame(); return true; }
        if ((k == KeyEvent.KEYCODE_BUTTON_START || k == KeyEvent.KEYCODE_MENU) && st != null && !st.slots.isEmpty()) {
            int idx = Math.max(0, Math.min(st.selected, st.slots.size() - 1));
            act.manageGame(st.slots.get(idx).game);
            return true;
        }
        if (k == KeyEvent.KEYCODE_BUTTON_START || k == KeyEvent.KEYCODE_MENU) { act.openSettingsPage(); return true; }
        if (st == null || st.slots.isEmpty()) return true;
        if (k == KeyEvent.KEYCODE_BUTTON_X) {
            if (st.selected == st.slots.size()) { act.addGame(); return true; }
            int idx = Math.max(0, Math.min(st.selected, st.slots.size() - 1));
            act.manageGame(st.slots.get(idx).game);
            return true;
        }
        int step = (k == KeyEvent.KEYCODE_BUTTON_L1) ? -1 : 1;
        int cur = st.selected < 0 ? 0 : st.selected;
        View t = tileAt(st, Math.max(0, Math.min(count(st) - 1, cur + step)));
        if (t != null) t.requestFocus();
        return true;
    }

    private static String activeUserName(MainActivity act) {
        List<Users.User> l = Users.list(act);
        String def = Users.defaultUid(act);
        if (l.isEmpty()) return "Player";
        for (Users.User u : l) if (u.uid.equals(def)) return u.name;
        return l.get(0).name;
    }

    private static String statusClockAndBattery(MainActivity act) {
        String time = new SimpleDateFormat("HH:mm", Locale.getDefault()).format(new Date());
        Intent bat = act.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        if (bat == null) return time;
        int lvl = bat.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
        int scale = bat.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
        if (lvl < 0 || scale <= 0) return time;
        int pct = Math.round(lvl * 100f / scale);
        return time + "   " + pct + "%";
    }

    static GradientDrawable round(int fill, float radiusPx, int stroke, int strokePx) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(radiusPx);
        if (strokePx > 0) g.setStroke(strokePx, stroke);
        return g;
    }

    /** a over b, a's share t */
    static int mix(int a, int b, float t) {
        return Color.rgb(Math.round(Color.red(a) * t + Color.red(b) * (1 - t)),
                Math.round(Color.green(a) * t + Color.green(b) * (1 - t)),
                Math.round(Color.blue(a) * t + Color.blue(b) * (1 - t)));
    }

    /**
     * The Home's background in the selected cover's colour: light, a tint at the top that fades to white;
     * dark, a glow from the upper left that fades to near black
     */
    static final class Wash extends Drawable {
        final Pal pal;
        final Paint paint = new Paint();
        int color;

        Wash(Pal pal, int color) { this.pal = pal; this.color = color; }

        void setColor(int c) { color = c; shade(); invalidateSelf(); }

        @Override protected void onBoundsChange(Rect b) { shade(); }

        private void shade() {
            Rect b = getBounds();
            if (b.isEmpty()) return;
            if (pal.dark) {
                paint.setShader(new RadialGradient(b.left + b.width() * 0.22f, b.top + b.height() * 0.3f, Math.max(b.width(), b.height()) * 0.95f,
                        new int[] {mix(color, pal.bg, 0.62f), mix(color, pal.bg, 0.22f), pal.bg}, new float[] {0f, 0.45f, 0.8f}, Shader.TileMode.CLAMP));
            } else {
                paint.setShader(new LinearGradient(0, b.top, 0, b.bottom,
                        new int[] {mix(color, pal.bg, 0.22f), mix(color, pal.bg, 0.08f), pal.bg}, new float[] {0f, 0.46f, 0.78f}, Shader.TileMode.CLAMP));
            }
        }

        @Override public void draw(Canvas c) { c.drawRect(getBounds(), paint); }
        @Override public void setAlpha(int a) {}
        @Override public void setColorFilter(ColorFilter cf) {}
        @Override public int getOpacity() { return PixelFormat.OPAQUE; }
    }

    /**
     * The selected tile's ring: a sweep of the two ring colours that turns once in 3.2 s, over a soft halo that breathes.
     * It redraws itself (about 30 times a second) only while it is drawn, so a Home in the background costs nothing;
     * with animations off (system setting) it stands still.
     */
    static final class Ring extends Drawable implements Runnable {
        final Pal pal;
        final float dp;
        final Paint ring = new Paint(Paint.ANTI_ALIAS_FLAG);
        final Paint halo = new Paint(Paint.ANTI_ALIAS_FLAG);
        final Matrix m = new Matrix();
        final RectF r = new RectF();
        final boolean live = ValueAnimator.areAnimatorsEnabled();
        final long t0 = SystemClock.uptimeMillis();
        SweepGradient sweep;

        Ring(Pal pal, float dp) {
            this.pal = pal;
            this.dp = dp;
            ring.setStyle(Paint.Style.STROKE);
            ring.setStrokeWidth(4 * dp);
            halo.setStyle(Paint.Style.STROKE);
            halo.setStrokeWidth(9 * dp);   // centred on the tile's edge: half of it glows outside (the row does not clip its tiles)
            halo.setColor(pal.ring1);
        }

        @Override protected void onBoundsChange(Rect b) {
            sweep = new SweepGradient(b.exactCenterX(), b.exactCenterY(), new int[] {pal.ring1, pal.ring2, pal.ring1, pal.ring2, pal.ring1}, null);
        }

        @Override public void draw(Canvas c) {
            Rect b = getBounds();
            if (sweep == null) onBoundsChange(b);
            long t = SystemClock.uptimeMillis() - t0;
            float rad = (COVER_RADIUS_DP + 5) * dp;
            // the halo: the ring's colour, wide and faint, its alpha breathing (0.18 .. 0.45 every 1.8 s)
            double phase = live ? (Math.sin(t / 1800.0 * 2 * Math.PI) + 1) / 2 : 1;
            halo.setAlpha((int) (255 * (0.18 + 0.27 * phase)));
            r.set(b);
            c.drawRoundRect(r, rad + 4 * dp, rad + 4 * dp, halo);
            // the ring, turning
            m.setRotate(live ? (t % 3200) * 360f / 3200f : 0, b.exactCenterX(), b.exactCenterY());
            sweep.setLocalMatrix(m);
            ring.setShader(sweep);
            r.set(b);
            r.inset(4 * dp, 4 * dp);
            c.drawRoundRect(r, rad, rad, ring);
            if (live) scheduleSelf(this, SystemClock.uptimeMillis() + 33);
        }

        @Override public void run() { invalidateSelf(); }
        @Override public void setAlpha(int a) {}
        @Override public void setColorFilter(ColorFilter cf) {}
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }
}
