package dev.nxnative.android;

import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.Configuration;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.os.BatteryManager;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * Isolated Nintendo Switch 2 Light Home screen for Banana Native, modeled closely on the Switch 2 menu:
 * pure light canvas, top avatar + clock/battery, floating game title over a horizontal tile rail with cyan-blue
 * gradient focus ring, pill-shaped bottom icon dock, hairline footer with handheld glyph and (+ Options / A OK).
 */
final class Switch2Home {
    private Switch2Home() {}

    // Switch 2 Light exact palette
    private static final int BG_WHITE = 0xFFFFFFFF;
    private static final int DOCK_PILL = 0xFFF2F3F7;
    private static final int CIRCLE_BG = 0xFFFFFFFF;
    private static final int HAIRLINE = 0x16000000;
    private static final int NINTENDO_RED = 0xFFE60012;
    private static final int TITLE_BLUE = 0xFF1B7EC2;
    private static final int CYAN = 0xFF00C2FF;
    private static final int FOCUS_INDIGO = 0xFF5A7BFF;
    private static final int INK = 0xFF1F242D;
    private static final int INK_2 = 0xFF667080;
    private static final int TAG_STATE = 0x52020001;

    private static final class Slot {
        final Game game;
        final FrameLayout tileFrame;
        final Ui.Action primary;
        final LinearLayout statusRow;

        Slot(Game game, FrameLayout tileFrame, Ui.Action primary, LinearLayout statusRow) {
            this.game = game;
            this.tileFrame = tileFrame;
            this.primary = primary;
            this.statusRow = statusRow;
        }
    }

    private static final class State {
        final List<Slot> slots = new ArrayList<>();
        HorizontalScrollView carousel;
        LinearLayout rail;
        TextView titleBar;
        FrameLayout statusHost;
        TextView dockHint;
        int selected = -1;
        String selectedDir;
    }

    private static State stateOf(MainActivity act) {
        View decor = act.getWindow().getDecorView();
        Object t = decor.getTag(TAG_STATE);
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
        State st = ensureState(act);
        st.slots.clear();
        st.selected = -1;

        float dp = act.getResources().getDisplayMetrics().density;
        boolean landscape = act.getResources().getConfiguration().screenWidthDp >= 600;

        act.getWindow().setDecorFitsSystemWindows(false);

        LinearLayout root = new LinearLayout(act);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(BG_WHITE);
        int padH = Math.round((landscape ? 26 : 16) * dp);
        int padT = Math.round((landscape ? 12 : 14) * dp);
        int padB = Math.round(10 * dp);

        root.addView(topBar(act, dp), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        View access = act.makeAccessCard();
        act.setAccessCardView(access);
        LinearLayout.LayoutParams acLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        acLp.topMargin = Math.round(8 * dp);
        root.addView(access, acLp);

        Ondevice.attach(act, root, root.getChildCount());
        if (root.getChildCount() > 2) {
            View last = root.getChildAt(root.getChildCount() - 1);
            if (last != access && last.getLayoutParams() instanceof LinearLayout.LayoutParams) {
                ((LinearLayout.LayoutParams) last.getLayoutParams()).topMargin = Math.round(8 * dp);
            }
        }

        // Main Switch 2 middle area: title above selected tile -> horizontal tiles -> subtle status -> pill dock
        LinearLayout center = new LinearLayout(act);
        center.setOrientation(LinearLayout.VERTICAL);
        center.setGravity(Gravity.CENTER_VERTICAL);
        root.addView(center, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));

        // Floating title row above tiles (Switch 2 signature light blue title)
        LinearLayout titleWrap = new LinearLayout(act);
        titleWrap.setOrientation(LinearLayout.HORIZONTAL);
        titleWrap.setGravity(Gravity.CENTER_VERTICAL);
        int titleInset = Math.round((landscape ? 32 : 12) * dp);
        titleWrap.setPadding(titleInset, 0, titleInset, Math.round(6 * dp));

        st.titleBar = new TextView(act);
        st.titleBar.setTextColor(TITLE_BLUE);
        st.titleBar.setTextSize(TypedValue.COMPLEX_UNIT_SP, landscape ? 18 : 16);
        st.titleBar.setTypeface(Typeface.create(Typeface.SANS_SERIF, 600, false));
        st.titleBar.setMaxLines(1);
        st.titleBar.setEllipsize(TextUtils.TruncateAt.END);
        titleWrap.addView(st.titleBar, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        st.statusHost = new FrameLayout(act);
        LinearLayout.LayoutParams shLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        shLp.leftMargin = Math.round(10 * dp);
        titleWrap.addView(st.statusHost, shLp);
        center.addView(titleWrap, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        st.carousel = new HorizontalScrollView(act);
        st.carousel.setHorizontalScrollBarEnabled(false);
        st.carousel.setClipToPadding(false);
        st.carousel.setClipChildren(false);
        st.carousel.setPadding(titleInset, Math.round(6 * dp), titleInset, Math.round(10 * dp));

        st.rail = new LinearLayout(act);
        st.rail.setOrientation(LinearLayout.HORIZONTAL);
        st.rail.setGravity(Gravity.CENTER_VERTICAL);
        st.rail.setClipChildren(false);
        st.rail.setClipToPadding(false);
        st.carousel.addView(st.rail, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        center.addView(st.carousel, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        // Centered Switch 2 floating system pill dock
        LinearLayout dockArea = new LinearLayout(act);
        dockArea.setOrientation(LinearLayout.VERTICAL);
        dockArea.setGravity(Gravity.CENTER_HORIZONTAL);
        LinearLayout.LayoutParams daLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        daLp.topMargin = Math.round((landscape ? 10 : 16) * dp);
        dockArea.addView(systemDock(act, st, dp, landscape), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        st.dockHint = new TextView(act);
        st.dockHint.setTextColor(INK_2);
        st.dockHint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        st.dockHint.setTypeface(Typeface.create(Typeface.SANS_SERIF, 600, false));
        st.dockHint.setGravity(Gravity.CENTER);
        st.dockHint.setVisibility(View.INVISIBLE);
        LinearLayout.LayoutParams dhLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        dhLp.topMargin = Math.round(4 * dp);
        dockArea.addView(st.dockHint, dhLp);
        center.addView(dockArea, daLp);

        root.addView(footerBar(act, st, dp), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        root.setPadding(padH, padT, padH, padB);
        root.setOnApplyWindowInsetsListener((v, in) -> {
            Insets i = in.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            root.setPadding(padH + i.left, padT + i.top, padH + i.right, padB + i.bottom);
            return in;
        });
        frame.addView(root, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        frame.requestApplyInsets();

        populate(act, st);
    }

    static void refresh(MainActivity act) {
        State st = stateOf(act);
        if (st == null || st.rail == null || !st.rail.isAttachedToWindow()) return;
        populate(act, st);
    }

    private static void populate(MainActivity act, State st) {
        float dp = act.getResources().getDisplayMetrics().density;
        boolean landscape = act.getResources().getConfiguration().screenWidthDp >= 600;
        st.slots.clear();
        st.rail.removeAllViews();
        st.statusHost.removeAllViews();
        st.selected = -1;

        List<Game> games = act.homeGames();
        if (games.isEmpty() && !Ondevice.showing()) {
            st.titleBar.setText("Add a game to get started");
            View emptyTile = buildEmptyTile(act, dp, landscape);
            st.rail.addView(emptyTile);
            if (!emptyTile.isInTouchMode()) emptyTile.requestFocus();
            return;
        }

        int tileDp = landscape ? 132 : 124;
        int gapPx = Math.round(12 * dp);
        View pc = Ondevice.cardView();
        if (pc != null && pc.getParent() instanceof ViewGroup) ((ViewGroup) pc.getParent()).removeView(pc);
        boolean pcPlaced = false;
        if (pc != null) {
            for (Game g : games) pcPlaced |= Ondevice.shows(g);
            if (!pcPlaced) {
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(Math.round(tileDp * 1.45f * dp), ViewGroup.LayoutParams.WRAP_CONTENT);
                lp.rightMargin = gapPx;
                st.rail.addView(pc, lp);
            }
        }

        int targetIdx = 0;
        for (int i = 0; i < games.size(); i++) {
            Game g = games.get(i);
            if (pc != null && Ondevice.shows(g)) {
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(Math.round(tileDp * 1.45f * dp), ViewGroup.LayoutParams.WRAP_CONTENT);
                lp.rightMargin = gapPx;
                st.rail.addView(pc, lp);
                pc = null;
                continue;
            }
            int idx = st.slots.size();
            if (g.gameDir.equals(st.selectedDir)) targetIdx = idx;
            Slot s = createSlot(act, st, g, idx, tileDp, dp);
            st.slots.add(s);

            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            if (idx > 0 || st.rail.getChildCount() > 0) lp.leftMargin = gapPx;
            st.rail.addView(s.tileFrame, lp);
            st.statusHost.addView(s.statusRow, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }

        if (!st.slots.isEmpty()) {
            final int init = Math.min(targetIdx, st.slots.size() - 1);
            select(st, init, dp, false);
            st.rail.post(() -> {
                if (init < st.slots.size()) {
                    Slot s = st.slots.get(init);
                    centerTile(st, s.tileFrame, false);
                    if (!s.tileFrame.isInTouchMode() && act.getCurrentFocus() == null) s.tileFrame.requestFocus();
                }
            });
        }
    }

    private static Slot createSlot(MainActivity act, State st, Game g, int idx, int tileDp, float dp) {
        FrameLayout frame = new FrameLayout(act);
        int sizePx = Math.round(tileDp * dp);
        int pad = Math.round(5 * dp);
        frame.setPadding(pad, pad, pad, pad);
        frame.setFocusable(true);
        frame.setFocusableInTouchMode(false);
        frame.setDefaultFocusHighlightEnabled(false);
        frame.setClickable(true);
        frame.setBackground(round(BG_WHITE, 16f * dp, HAIRLINE, Math.max(1, Math.round(dp))));
        frame.setContentDescription(g.name);

        TextView iconTile = Ui.tile(act, g.name, tileDp - 8);
        iconTile.setBackground(round(0xFF2896E8, 12f * dp, 0, 0));
        iconTile.setTextColor(Color.WHITE);
        frame.addView(iconTile, new FrameLayout.LayoutParams(sizePx - pad * 2, sizePx - pad * 2));
        GameMeta.loadControl(new File(g.gameDir), Edition.control(act, g), m -> { if (m.icon != null) Ui.tileIcon(iconTile, m.icon); });

        // Compact status badge (kept attached in statusHost so MainActivity.check/updateTick update safely)
        boolean night = (act.getResources().getConfiguration().uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES;
        LinearLayout statusRow = new LinearLayout(act);
        statusRow.setOrientation(LinearLayout.HORIZONTAL);
        statusRow.setGravity(Gravity.CENTER_VERTICAL);
        statusRow.setVisibility(View.GONE);
        statusRow.setBackground(round(night ? 0xFF1F2736 : DOCK_PILL, 999f * dp, HAIRLINE, Math.max(1, Math.round(dp))));
        statusRow.setPadding(Math.round(10 * dp), Math.round(3 * dp), Math.round(10 * dp), Math.round(3 * dp));

        boolean other = Profile.of(g.titleId) == null;
        TextView status = Ui.status(act, other ? "Not in this app version" : "Checking\u2026", other ? R.color.bn_danger : R.color.bn_text_2);
        status.setTextSize(11);
        statusRow.addView(status, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        // Reuse MainActivity.launch + readiness pipeline cleanly via Ui.Action holder
        Ui.Action play = Ui.action(act, 0, "OK", Ui.Kind.PRIMARY, v -> act.launch(g));
        if (other) {
            play.setEnabled(false);
            TextView why = Ui.warnChip(act, "Why?", "Not in this app version", Profile.missing(g.titleId, g.name));
            LinearLayout.LayoutParams wl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            wl.leftMargin = Math.round(6 * dp);
            statusRow.addView(why, wl);
        } else {
            act.checkCard(g, status, play, statusRow);
        }

        // Controller focus selects; tap selects first if unselected, else launches (Switch 2 style!)
        frame.setOnFocusChangeListener((v, has) -> {
            if (has) select(st, idx, dp, true);
        });
        frame.setOnClickListener(v -> {
            if (st.selected != idx && frame.isInTouchMode()) {
                select(st, idx, dp, true);
            } else if (play.isEnabled()) {
                play.performClick();
            } else {
                act.manageGame(g);
            }
        });
        frame.setOnLongClickListener(v -> { act.manageGame(g); return true; });

        return new Slot(g, frame, play, statusRow);
    }

    private static void select(State st, int idx, float dp, boolean animate) {
        if (idx < 0 || idx >= st.slots.size()) return;
        if (st.selected >= 0 && st.selected < st.slots.size() && st.selected != idx) {
            Slot prev = st.slots.get(st.selected);
            prev.tileFrame.setBackground(round(BG_WHITE, 16f * dp, HAIRLINE, Math.max(1, Math.round(dp))));
            prev.tileFrame.setScaleX(1f);
            prev.tileFrame.setScaleY(1f);
            prev.statusRow.setVisibility(View.GONE);
        }
        Slot cur = st.slots.get(idx);
        st.selected = idx;
        st.selectedDir = cur.game.gameDir;
        cur.tileFrame.setBackground(switch2FocusBorder(dp));
        cur.tileFrame.setScaleX(1.03f);
        cur.tileFrame.setScaleY(1.03f);
        cur.statusRow.setVisibility(View.VISIBLE);
        if (st.titleBar != null) st.titleBar.setText(cur.game.name);
        centerTile(st, cur.tileFrame, animate);
    }

    private static Drawable switch2FocusBorder(float dp) {
        final float radius = 17f * dp;
        final float stroke = Math.max(4f, 4f * dp);
        return new Drawable() {
            final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
            final Paint halo = new Paint(Paint.ANTI_ALIAS_FLAG);
            final Paint ring = new Paint(Paint.ANTI_ALIAS_FLAG);
            final RectF rect = new RectF();
            @Override public void draw(Canvas c) {
                rect.set(getBounds());
                fill.setColor(BG_WHITE);
                c.drawRoundRect(rect, radius, radius, fill);
                halo.setStyle(Paint.Style.STROKE);
                halo.setStrokeWidth(stroke + 2.5f * dp);
                halo.setColor(0x3800C2FF);
                RectF hr = new RectF(rect);
                hr.inset(stroke * 0.5f, stroke * 0.5f);
                c.drawRoundRect(hr, radius - stroke * 0.4f, radius - stroke * 0.4f, halo);
                rect.inset(stroke / 2f, stroke / 2f);
                ring.setStyle(Paint.Style.STROKE);
                ring.setStrokeWidth(stroke);
                ring.setShader(new LinearGradient(rect.left, rect.top, rect.right, rect.bottom, CYAN, FOCUS_INDIGO, Shader.TileMode.CLAMP));
                c.drawRoundRect(rect, radius - stroke / 2f, radius - stroke / 2f, ring);
            }
            @Override public void setAlpha(int a) {}
            @Override public void setColorFilter(android.graphics.ColorFilter cf) {}
            @Override public int getOpacity() { return android.graphics.PixelFormat.TRANSLUCENT; }
        };
    }

    private static void centerTile(State st, View tile, boolean smooth) {
        if (st.carousel == null || tile == null) return;
        Runnable run = () -> {
            int cw = st.carousel.getWidth();
            int tw = tile.getWidth();
            if (cw <= 0 || tw <= 0) return;
            int x = Math.max(0, tile.getLeft() - (cw - tw) / 2);
            if (smooth) st.carousel.smoothScrollTo(x, 0);
            else st.carousel.scrollTo(x, 0);
        };
        if (tile.getWidth() > 0 && st.carousel.getWidth() > 0) run.run();
        else tile.post(run);
    }

    private static View buildEmptyTile(MainActivity act, float dp, boolean landscape) {
        LinearLayout card = new LinearLayout(act);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setGravity(Gravity.CENTER);
        card.setFocusable(true);
        card.setClickable(true);
        card.setBackground(switch2FocusBorder(dp));
        int pad = Math.round(22 * dp);
        card.setPadding(pad, pad, pad, pad);
        card.setMinimumWidth(Math.round((landscape ? 260 : 220) * dp));

        TextView plus = new TextView(act);
        plus.setText("\uff0b");
        plus.setTextSize(TypedValue.COMPLEX_UNIT_SP, 26);
        plus.setTextColor(Color.WHITE);
        plus.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        plus.setGravity(Gravity.CENTER);
        plus.setBackground(round(NINTENDO_RED, 999f * dp, 0, 0));
        int bs = Math.round(50 * dp);
        card.addView(plus, new LinearLayout.LayoutParams(bs, bs));

        TextView h = new TextView(act);
        h.setText("Add game");
        h.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        h.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        h.setTextColor(INK);
        LinearLayout.LayoutParams hl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hl.topMargin = Math.round(10 * dp);
        card.addView(h, hl);

        card.setOnClickListener(v -> act.addGame());
        return card;
    }

    private static View topBar(MainActivity act, float dp) {
        LinearLayout bar = new LinearLayout(act);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);

        // Minimal Switch 2 circular avatar button on top-left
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
        avatar.setContentDescription("User: " + userName);
        avatar.setOnClickListener(v -> UsersUi.dialog(act, () -> {
            String n = activeUserName(act);
            avatar.setText(n.isEmpty() ? "P" : n.substring(0, 1).toUpperCase(Locale.ROOT));
            avatar.setContentDescription("User: " + n);
        }));
        avatar.setOnFocusChangeListener((v, has) -> {
            v.setScaleX(has ? 1.12f : 1f);
            v.setScaleY(has ? 1.12f : 1f);
            v.setBackground(round(NINTENDO_RED, 999f * dp, has ? CYAN : 0x24000000, has ? Math.max(2, Math.round(2.5f * dp)) : Math.max(1, Math.round(dp))));
        });
        int av = Math.round(34 * dp);
        bar.addView(avatar, new LinearLayout.LayoutParams(av, av));

        bar.addView(new View(act), new LinearLayout.LayoutParams(0, 1, 1f));

        // Top-right clean clock + battery glyph (matching Switch 2 status corner)
        TextView sysInfo = new TextView(act);
        sysInfo.setText(statusClockAndBattery(act));
        sysInfo.setTextColor(INK);
        sysInfo.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        sysInfo.setTypeface(Typeface.create(Typeface.SANS_SERIF, 600, false));
        bar.addView(sysInfo, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        return bar;
    }

    private static View systemDock(MainActivity act, State st, float dp, boolean landscape) {
        LinearLayout dock = new LinearLayout(act);
        dock.setOrientation(LinearLayout.HORIZONTAL);
        dock.setGravity(Gravity.CENTER);
        dock.setBackground(round(DOCK_PILL, 999f * dp, 0, 0));
        int ph = Math.round((landscape ? 14 : 10) * dp);
        int pv = Math.round(6 * dp);
        dock.setPadding(ph, pv, ph, pv);

        int gap = Math.round((landscape ? 10 : 6) * dp);
        dock.addView(dockCircle(act, st, "\uff0b", "Add game", NINTENDO_RED, Color.WHITE, dp, act::addGame));
        dock.addView(spacer(act, gap));
        dock.addView(dockCircle(act, st, "\ud83d\udcc1", "Folders", CIRCLE_BG, 0xFFE68A00, dp, () -> Folders.dialog(act)));
        dock.addView(spacer(act, gap));
        dock.addView(dockCircle(act, st, "\ud83c\udfae", "GPU driver", CIRCLE_BG, 0xFF198754, dp, () -> GpuDriver.dialog(act, MainActivity.REQ_DRIVER)));
        dock.addView(spacer(act, gap));
        dock.addView(dockCircle(act, st, "\ud83d\udc64", "Users", CIRCLE_BG, TITLE_BLUE, dp, () -> UsersUi.dialog(act, () -> refresh(act))));
        dock.addView(spacer(act, gap));
        dock.addView(dockCircle(act, st, "\ud83e\uddf9", "Storage", CIRCLE_BG, 0xFF0097A7, dp, () -> StorageUi.dialog(act)));
        dock.addView(spacer(act, gap));
        dock.addView(dockCircle(act, st, "\u2699", "System Settings", CIRCLE_BG, INK_2, dp, act::openSettingsPage));

        return dock;
    }

    private static View spacer(MainActivity act, int px) {
        View v = new View(act);
        v.setLayoutParams(new LinearLayout.LayoutParams(px, 1));
        return v;
    }

    private static View dockCircle(MainActivity act, State st, String glyph, String label, int bg, int fg, float dp, Runnable onClick) {
        TextView c = new TextView(act);
        c.setText(glyph);
        c.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        c.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        c.setTextColor(fg);
        c.setGravity(Gravity.CENTER);
        c.setFocusable(true);
        c.setDefaultFocusHighlightEnabled(false);
        c.setClickable(true);
        c.setContentDescription(label);
        c.setBackground(round(bg, 999f * dp, bg == NINTENDO_RED ? 0 : HAIRLINE, bg == NINTENDO_RED ? 0 : Math.max(1, Math.round(dp))));
        int sz = Math.round(38 * dp);
        c.setLayoutParams(new LinearLayout.LayoutParams(sz, sz));
        c.setOnClickListener(v -> onClick.run());
        c.setOnFocusChangeListener((v, has) -> {
            v.setScaleX(has ? 1.12f : 1f);
            v.setScaleY(has ? 1.12f : 1f);
            v.setBackground(round(bg, 999f * dp, has ? CYAN : HAIRLINE, has ? Math.max(2, Math.round(2.5f * dp)) : (bg == NINTENDO_RED ? 0 : Math.max(1, Math.round(dp)))));
            if (st.dockHint != null) {
                st.dockHint.setText(has ? label : "");
                st.dockHint.setVisibility(has ? View.VISIBLE : View.INVISIBLE);
            }
        });
        return c;
    }

    private static View footerBar(MainActivity act, State st, float dp) {
        LinearLayout wrap = new LinearLayout(act);
        wrap.setOrientation(LinearLayout.VERTICAL);

        View divider = new View(act);
        divider.setBackgroundColor(HAIRLINE);
        wrap.addView(divider, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Math.max(1, Math.round(dp))));

        LinearLayout row = new LinearLayout(act);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(Math.round(4 * dp), Math.round(8 * dp), Math.round(4 * dp), 0);

        // Bottom-left miniature handheld icon (Switch 2 signature)
        View handheld = new View(act) {
            final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            final RectF r = new RectF();
            @Override protected void onDraw(Canvas c) {
                float s = dp;
                p.setColor(INK);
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
        tag.setTextColor(INK_2);
        tag.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        LinearLayout.LayoutParams tgLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        tgLp.leftMargin = Math.round(8 * dp);
        row.addView(tag, tgLp);

        // Bottom-right clickable Switch 2 prompts: (+ Options) (A OK)
        View optPrompt = promptChip(act, "X / +", "Options", dp, () -> {
            if (!st.slots.isEmpty() && st.selected >= 0 && st.selected < st.slots.size()) {
                act.manageGame(st.slots.get(st.selected).game);
            }
        });
        row.addView(optPrompt);

        View okPrompt = promptChip(act, "A", "OK", dp, () -> {
            if (!st.slots.isEmpty() && st.selected >= 0 && st.selected < st.slots.size()) {
                Slot s = st.slots.get(st.selected);
                if (s.primary.isEnabled()) s.primary.performClick();
                else act.manageGame(s.game);
            }
        });
        LinearLayout.LayoutParams okLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        okLp.leftMargin = Math.round(14 * dp);
        row.addView(okPrompt, okLp);

        wrap.addView(row, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return wrap;
    }

    private static View promptChip(MainActivity act, String badge, String label, float dp, Runnable onClick) {
        LinearLayout item = new LinearLayout(act);
        item.setOrientation(LinearLayout.HORIZONTAL);
        item.setGravity(Gravity.CENTER_VERTICAL);
        item.setClickable(true);
        item.setFocusable(false);
        item.setPadding(Math.round(4 * dp), Math.round(2 * dp), Math.round(4 * dp), Math.round(2 * dp));
        item.setOnClickListener(v -> onClick.run());

        TextView b = new TextView(act);
        b.setText(badge);
        b.setTextColor(Color.WHITE);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        b.setTypeface(Typeface.create(Typeface.SANS_SERIF, 800, false));
        b.setGravity(Gravity.CENTER);
        b.setBackground(round(INK, 999f * dp, 0, 0));
        int h = Math.round(18 * dp);
        int hp = Math.round(6 * dp);
        b.setPadding(hp, 0, hp, 0);
        b.setMinimumWidth(h);
        item.addView(b, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, h));

        TextView l = new TextView(act);
        l.setText(label);
        l.setTextColor(INK);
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
        if (k != KeyEvent.KEYCODE_BUTTON_X && k != KeyEvent.KEYCODE_BUTTON_Y
                && k != KeyEvent.KEYCODE_BUTTON_START && k != KeyEvent.KEYCODE_MENU
                && k != KeyEvent.KEYCODE_BUTTON_L1 && k != KeyEvent.KEYCODE_BUTTON_R1) {
            return false;
        }
        if (e.getAction() != KeyEvent.ACTION_DOWN || e.getRepeatCount() != 0) return true;
        State st = stateOf(act);
        if (k == KeyEvent.KEYCODE_BUTTON_Y) { act.addGame(); return true; }
        if ((k == KeyEvent.KEYCODE_BUTTON_START || k == KeyEvent.KEYCODE_MENU) && st != null && !st.slots.isEmpty()) {
            // Switch 2 '+' opens Options for selected game; also accessible via X or Settings icon
            int idx = Math.max(0, Math.min(st.selected, st.slots.size() - 1));
            act.manageGame(st.slots.get(idx).game);
            return true;
        }
        if (k == KeyEvent.KEYCODE_BUTTON_START || k == KeyEvent.KEYCODE_MENU) { act.openSettingsPage(); return true; }
        if (st == null || st.slots.isEmpty()) return true;
        if (k == KeyEvent.KEYCODE_BUTTON_X) {
            int idx = Math.max(0, Math.min(st.selected, st.slots.size() - 1));
            act.manageGame(st.slots.get(idx).game);
            return true;
        }
        int step = (k == KeyEvent.KEYCODE_BUTTON_L1) ? -1 : 1;
        int cur = st.selected < 0 ? 0 : st.selected;
        int next = Math.max(0, Math.min(st.slots.size() - 1, cur + step));
        st.slots.get(next).tileFrame.requestFocus();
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

    private static GradientDrawable round(int fill, float radiusPx, int stroke, int strokePx) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(radiusPx);
        if (strokePx > 0) g.setStroke(strokePx, stroke);
        return g;
    }
}
