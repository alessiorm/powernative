package dev.nxnative.android;

import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Typeface;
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
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * Isolated Nintendo Switch 2 Light Home screen for Banana Native:
 * horizontal game carousel, glowing cyan focus selection, A-to-play / X-to-settings controller bindings,
 * circular bottom system dock, and controller legend strip. Reuses MainActivity's existing check/launch/manage/Ondevice
 * logic via tiny hooks so upstream merges stay conflict-free.
 */
final class Switch2Home {
    private Switch2Home() {}

    // Switch 2 Light palette
    private static final int BG_LIGHT = 0xFFF1F3F7;
    private static final int SURFACE = 0xFFFFFFFF;
    private static final int PILL_BG = 0xFFE3E7EF;
    private static final int HAIRLINE = 0x1A1A2233;
    private static final int CYAN = 0xFF00C2FF;
    private static final int CYAN_GLOW = 0xFF00D4FF;
    private static final int CORAL = 0xFFFF4D5A;
    private static final int INK = 0xFF181E29;
    private static final int INK_2 = 0xFF5D687A;
    private static final int INK_ON_CYAN = 0xFF071622;
    private static final int TAG_STATE = 0x52020001;

    private static final class Slot {
        final Game game;
        final FrameLayout tileFrame;
        final Ui.Action primary;
        final LinearLayout detail;

        Slot(Game game, FrameLayout tileFrame, Ui.Action primary, LinearLayout detail) {
            this.game = game;
            this.tileFrame = tileFrame;
            this.primary = primary;
            this.detail = detail;
        }
    }

    private static final class State {
        final List<Slot> slots = new ArrayList<>();
        HorizontalScrollView carousel;
        LinearLayout rail;
        FrameLayout detailHost;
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

        ScrollView scroll = new ScrollView(act);
        scroll.setFillViewport(true);
        scroll.setBackgroundColor(BG_LIGHT);
        scroll.setVerticalScrollBarEnabled(false);

        LinearLayout root = new LinearLayout(act);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER_HORIZONTAL);
        int padH = Math.round((landscape ? 24 : 16) * dp);
        int padV = Math.round(10 * dp);
        root.setPadding(padH, padV, padH, padV);

        root.addView(topBar(act, dp), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        View access = act.makeAccessCard();
        act.setAccessCardView(access);
        LinearLayout.LayoutParams acLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        acLp.topMargin = Math.round(10 * dp);
        root.addView(access, acLp);

        Ondevice.attach(act, root, root.getChildCount());
        if (root.getChildCount() > 2) {
            View last = root.getChildAt(root.getChildCount() - 1);
            if (last != access && last.getLayoutParams() instanceof LinearLayout.LayoutParams) {
                ((LinearLayout.LayoutParams) last.getLayoutParams()).topMargin = Math.round(10 * dp);
            }
        }

        // Middle flex container for carousel + selected game bar
        LinearLayout center = new LinearLayout(act);
        center.setOrientation(LinearLayout.VERTICAL);
        center.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams cLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f);
        cLp.topMargin = Math.round(6 * dp);
        cLp.bottomMargin = Math.round(6 * dp);
        root.addView(center, cLp);

        st.carousel = new HorizontalScrollView(act);
        st.carousel.setHorizontalScrollBarEnabled(false);
        st.carousel.setClipToPadding(false);
        st.carousel.setClipChildren(false);
        int sideInset = Math.round((landscape ? 36 : 16) * dp);
        st.carousel.setPadding(sideInset, Math.round(12 * dp), sideInset, Math.round(12 * dp));

        st.rail = new LinearLayout(act);
        st.rail.setOrientation(LinearLayout.HORIZONTAL);
        st.rail.setGravity(Gravity.CENTER_VERTICAL);
        st.rail.setClipChildren(false);
        st.rail.setClipToPadding(false);
        st.carousel.addView(st.rail, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        center.addView(st.carousel, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        st.detailHost = new FrameLayout(act);
        LinearLayout.LayoutParams dhLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        dhLp.topMargin = Math.round(6 * dp);
        center.addView(st.detailHost, dhLp);

        root.addView(systemDock(act, dp, landscape), new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        LinearLayout legend = controllerLegend(act, dp);
        LinearLayout.LayoutParams lgLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lgLp.topMargin = Math.round(8 * dp);
        root.addView(legend, lgLp);

        scroll.addView(root, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        scroll.setOnApplyWindowInsetsListener((v, in) -> {
            Insets i = in.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            root.setPadding(padH + i.left, padV + i.top, padH + i.right, padV + i.bottom);
            return in;
        });
        frame.addView(scroll, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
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
        st.detailHost.removeAllViews();
        st.selected = -1;

        List<Game> games = act.homeGames();
        if (games.isEmpty() && !Ondevice.showing()) {
            View emptyTile = buildEmptyTile(act, dp, landscape);
            st.rail.addView(emptyTile);
            if (!emptyTile.isInTouchMode()) emptyTile.requestFocus();
            return;
        }

        int tileDp = landscape ? 148 : 132;
        int gapPx = Math.round(16 * dp);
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
            if (idx > 0 || st.rail.getChildCount() > 0) lp.leftMargin = Math.round(14 * dp);
            st.rail.addView(s.tileFrame, lp);
            st.detailHost.addView(s.detail, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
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
        int pad = Math.round(4 * dp);
        frame.setPadding(pad, pad, pad, pad);
        frame.setFocusable(true);
        frame.setFocusableInTouchMode(false);
        frame.setClickable(true);
        frame.setBackground(round(SURFACE, 22f * dp, HAIRLINE, Math.max(1, Math.round(dp))));
        frame.setElevation(4f * dp);
        frame.setContentDescription(g.name);

        TextView iconTile = Ui.tile(act, g.name, tileDp - 8);
        iconTile.setBackground(round(0xFF00B8F0, 18f * dp, 0, 0));
        iconTile.setTextColor(Color.WHITE);
        frame.addView(iconTile, new FrameLayout.LayoutParams(sizePx - pad * 2, sizePx - pad * 2));
        GameMeta.loadControl(new File(g.gameDir), Edition.control(act, g), m -> { if (m.icon != null) Ui.tileIcon(iconTile, m.icon); });

        // Detail panel (kept attached in detailHost so MainActivity.check/updateTick always find a live parent)
        LinearLayout detail = new LinearLayout(act);
        detail.setOrientation(LinearLayout.VERTICAL);
        detail.setGravity(Gravity.CENTER_HORIZONTAL);
        detail.setVisibility(View.GONE);
        int dPad = Math.round(12 * dp);
        detail.setPadding(dPad, Math.round(6 * dp), dPad, Math.round(4 * dp));

        TextView title = new TextView(act);
        title.setText(g.name);
        title.setTextColor(INK);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        title.setTypeface(Typeface.create(Typeface.SANS_SERIF, 800, false));
        title.setGravity(Gravity.CENTER);
        title.setMaxLines(1);
        title.setEllipsize(TextUtils.TruncateAt.END);
        detail.addView(title, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        boolean night = (act.getResources().getConfiguration().uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES;
        LinearLayout statusRow = new LinearLayout(act);
        statusRow.setOrientation(LinearLayout.HORIZONTAL);
        statusRow.setGravity(Gravity.CENTER);
        statusRow.setBackground(round(night ? 0xFF1E2634 : SURFACE, 999f * dp, HAIRLINE, Math.max(1, Math.round(dp))));
        statusRow.setPadding(Math.round(12 * dp), Math.round(4 * dp), Math.round(12 * dp), Math.round(4 * dp));
        boolean other = Profile.of(g.titleId) == null;
        TextView status = Ui.status(act, other ? "Not in this app version" : "Checking\u2026", other ? R.color.bn_danger : R.color.bn_text_2);
        status.setTextSize(12);
        statusRow.addView(status, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        LinearLayout.LayoutParams srLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        srLp.topMargin = Math.round(6 * dp);
        detail.addView(statusRow, srLp);

        LinearLayout actions = new LinearLayout(act);
        actions.setOrientation(LinearLayout.HORIZONTAL);
        actions.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams actLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        actLp.topMargin = Math.round(10 * dp);
        detail.addView(actions, actLp);

        Ui.Action play = Ui.action(act, 0, "Play", Ui.Kind.PRIMARY, v -> act.launch(g));
        styleSwitchAction(play, true, dp);
        play.setMinimumHeight(Math.round(44 * dp));
        play.setPadding(Math.round(22 * dp), 0, Math.round(22 * dp), 0);
        actions.addView(play, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        Ui.Action opts = Ui.action(act, R.drawable.ic_settings, "Options", Ui.Kind.TONAL, v -> act.manageGame(g));
        styleSwitchAction(opts, false, dp);
        opts.setMinimumHeight(Math.round(44 * dp));
        opts.setPadding(Math.round(16 * dp), 0, Math.round(16 * dp), 0);
        LinearLayout.LayoutParams opLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        opLp.leftMargin = Math.round(10 * dp);
        actions.addView(opts, opLp);

        if (other) {
            play.setEnabled(false);
            TextView why = Ui.warnChip(act, "Why?", "Not in this app version", Profile.missing(g.titleId, g.name));
            LinearLayout.LayoutParams wl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            wl.leftMargin = Math.round(8 * dp);
            statusRow.addView(why, wl);
        } else {
            act.checkCard(g, status, play, statusRow);
        }

        // Controller focus selects; tap selects if unselected, else triggers play (or Options if disabled)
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

        return new Slot(g, frame, play, detail);
    }

    private static void styleSwitchAction(Ui.Action a, boolean primary, float dp) {
        a.setBackground(round(primary ? CYAN : PILL_BG, 999f * dp, primary ? 0 : HAIRLINE, primary ? 0 : Math.max(1, Math.round(dp))));
        a.label.setTextColor(primary ? INK_ON_CYAN : INK);
        a.label.setTextSize(15);
        a.setOnFocusChangeListener((v, has) -> {
            v.setScaleX(has ? 1.05f : 1f);
            v.setScaleY(has ? 1.05f : 1f);
            v.setBackground(round(primary ? CYAN : SURFACE, 999f * dp, has ? (primary ? INK_ON_CYAN : CYAN_GLOW) : HAIRLINE,
                    has ? Math.max(2, Math.round(2.5f * dp)) : (primary ? 0 : Math.max(1, Math.round(dp)))));
        });
    }

    private static void select(State st, int idx, float dp, boolean animate) {
        if (idx < 0 || idx >= st.slots.size()) return;
        if (st.selected >= 0 && st.selected < st.slots.size() && st.selected != idx) {
            Slot prev = st.slots.get(st.selected);
            prev.tileFrame.setBackground(round(SURFACE, 22f * dp, HAIRLINE, Math.max(1, Math.round(dp))));
            prev.tileFrame.setElevation(4f * dp);
            prev.tileFrame.setScaleX(1f);
            prev.tileFrame.setScaleY(1f);
            prev.detail.setVisibility(View.GONE);
        }
        Slot cur = st.slots.get(idx);
        st.selected = idx;
        st.selectedDir = cur.game.gameDir;
        cur.tileFrame.setBackground(round(SURFACE, 22f * dp, CYAN_GLOW, Math.max(3, Math.round(3.5f * dp))));
        cur.tileFrame.setElevation(12f * dp);
        cur.tileFrame.setScaleX(1.06f);
        cur.tileFrame.setScaleY(1.06f);
        cur.detail.setVisibility(View.VISIBLE);
        centerTile(st, cur.tileFrame, animate);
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
        card.setBackground(round(SURFACE, 24f * dp, CYAN_GLOW, Math.max(2, Math.round(2.5f * dp))));
        card.setElevation(8f * dp);
        int pad = Math.round(24 * dp);
        card.setPadding(pad, pad, pad, pad);
        card.setMinimumWidth(Math.round((landscape ? 280 : 240) * dp));

        TextView plus = new TextView(act);
        plus.setText("＋");
        plus.setTextSize(TypedValue.COMPLEX_UNIT_SP, 28);
        plus.setTextColor(INK_ON_CYAN);
        plus.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        plus.setGravity(Gravity.CENTER);
        plus.setBackground(round(CYAN, 999f * dp, 0, 0));
        int bs = Math.round(56 * dp);
        card.addView(plus, new LinearLayout.LayoutParams(bs, bs));

        TextView h = new TextView(act);
        h.setText("Add your first game");
        h.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17);
        h.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        h.setTextColor(INK);
        LinearLayout.LayoutParams hl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hl.topMargin = Math.round(12 * dp);
        card.addView(h, hl);

        TextView sub = new TextView(act);
        sub.setText("Pick a dump folder, .nup or .nsp / .xci");
        sub.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        sub.setTextColor(INK_2);
        sub.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams sl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        sl.topMargin = Math.round(4 * dp);
        card.addView(sub, sl);

        card.setOnClickListener(v -> act.addGame());
        return card;
    }

    private static View topBar(MainActivity act, float dp) {
        LinearLayout bar = new LinearLayout(act);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);

        // User avatar pill
        String userName = activeUserName(act);
        String initial = userName.isEmpty() ? "P" : userName.substring(0, 1).toUpperCase(Locale.ROOT);
        LinearLayout userPill = new LinearLayout(act);
        userPill.setOrientation(LinearLayout.HORIZONTAL);
        userPill.setGravity(Gravity.CENTER_VERTICAL);
        userPill.setFocusable(true);
        userPill.setClickable(true);
        userPill.setBackground(round(SURFACE, 999f * dp, HAIRLINE, Math.max(1, Math.round(dp))));
        userPill.setElevation(2f * dp);
        int ph = Math.round(6 * dp);
        userPill.setPadding(ph, ph, Math.round(12 * dp), ph);

        TextView avatar = new TextView(act);
        avatar.setText(initial);
        avatar.setGravity(Gravity.CENTER);
        avatar.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        avatar.setTypeface(Typeface.create(Typeface.SANS_SERIF, 800, false));
        avatar.setTextColor(Color.WHITE);
        avatar.setBackground(round(CORAL, 999f * dp, 0, 0));
        int av = Math.round(28 * dp);
        userPill.addView(avatar, new LinearLayout.LayoutParams(av, av));

        TextView uName = new TextView(act);
        uName.setText(userName);
        uName.setTextColor(INK);
        uName.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        uName.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        uName.setMaxLines(1);
        uName.setEllipsize(TextUtils.TruncateAt.END);
        LinearLayout.LayoutParams unLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        unLp.leftMargin = Math.round(8 * dp);
        userPill.addView(uName, unLp);

        Runnable syncUser = () -> {
            String n = activeUserName(act);
            uName.setText(n);
            avatar.setText(n.isEmpty() ? "P" : n.substring(0, 1).toUpperCase(Locale.ROOT));
        };
        userPill.setOnClickListener(v -> UsersUi.dialog(act, syncUser));
        focusRing(userPill, SURFACE, dp);
        bar.addView(userPill, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        TextView buildTag = new TextView(act);
        buildTag.setText("Banana Native \u00b7 " + Prefs.buildId());
        buildTag.setTextColor(INK_2);
        buildTag.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        buildTag.setMaxLines(1);
        buildTag.setEllipsize(TextUtils.TruncateAt.END);
        LinearLayout.LayoutParams btLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        btLp.leftMargin = Math.round(12 * dp);
        bar.addView(buildTag, btLp);

        // Clock + battery status
        TextView sysInfo = new TextView(act);
        sysInfo.setText(statusClockAndBattery(act));
        sysInfo.setTextColor(INK);
        sysInfo.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        sysInfo.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        LinearLayout.LayoutParams siLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        siLp.rightMargin = Math.round(10 * dp);
        bar.addView(sysInfo, siLp);

        ImageView gear = new ImageView(act);
        gear.setImageResource(R.drawable.ic_settings);
        gear.setColorFilter(INK);
        gear.setScaleType(ImageView.ScaleType.CENTER);
        gear.setFocusable(true);
        gear.setClickable(true);
        gear.setContentDescription("Settings");
        gear.setBackground(round(SURFACE, 999f * dp, HAIRLINE, Math.max(1, Math.round(dp))));
        gear.setElevation(2f * dp);
        gear.setOnClickListener(v -> act.openSettingsPage());
        focusRing(gear, SURFACE, dp);
        int gs = Math.round(38 * dp);
        bar.addView(gear, new LinearLayout.LayoutParams(gs, gs));

        return bar;
    }

    private static View systemDock(MainActivity act, float dp, boolean landscape) {
        LinearLayout dock = new LinearLayout(act);
        dock.setOrientation(LinearLayout.HORIZONTAL);
        dock.setGravity(Gravity.CENTER);
        dock.setBackground(round(SURFACE, 999f * dp, HAIRLINE, Math.max(1, Math.round(dp))));
        dock.setElevation(4f * dp);
        int ph = Math.round((landscape ? 18 : 10) * dp);
        int pv = Math.round(8 * dp);
        dock.setPadding(ph, pv, ph, pv);

        int gap = Math.round((landscape ? 14 : 6) * dp);
        dock.addView(dockButton(act, "\uff0b", "Add", CORAL, Color.WHITE, dp, act::addGame));
        dock.addView(spacer(act, gap));
        dock.addView(dockButton(act, "\ud83d\udcc1", "Folders", PILL_BG, INK, dp, () -> Folders.dialog(act)));
        dock.addView(spacer(act, gap));
        dock.addView(dockButton(act, "\ud83c\udfae", "Drivers", PILL_BG, INK, dp, () -> GpuDriver.dialog(act, MainActivity.REQ_DRIVER)));
        dock.addView(spacer(act, gap));
        dock.addView(dockButton(act, "\ud83d\udc64", "Users", PILL_BG, INK, dp, () -> UsersUi.dialog(act, () -> refresh(act))));
        dock.addView(spacer(act, gap));
        dock.addView(dockButton(act, "\ud83e\uddf9", "Storage", PILL_BG, INK, dp, () -> StorageUi.dialog(act)));
        dock.addView(spacer(act, gap));
        dock.addView(dockButton(act, "\u2699", "Settings", 0xFFD9F5FF, 0xFF0077A3, dp, act::openSettingsPage));

        return dock;
    }

    private static View spacer(MainActivity act, int px) {
        View v = new View(act);
        v.setLayoutParams(new LinearLayout.LayoutParams(px, 1));
        return v;
    }

    private static View dockButton(MainActivity act, String glyph, String label, int bg, int fg, float dp, Runnable onClick) {
        LinearLayout col = new LinearLayout(act);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.CENTER_HORIZONTAL);
        col.setFocusable(true);
        col.setClickable(true);
        col.setContentDescription(label);
        int p = Math.round(4 * dp);
        col.setPadding(p, p, p, p);

        TextView circle = new TextView(act);
        circle.setText(glyph);
        circle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17);
        circle.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        circle.setTextColor(fg);
        circle.setGravity(Gravity.CENTER);
        circle.setBackground(round(bg, 999f * dp, 0, 0));
        int cs = Math.round(42 * dp);
        col.addView(circle, new LinearLayout.LayoutParams(cs, cs));

        TextView lbl = new TextView(act);
        lbl.setText(label);
        lbl.setTextColor(INK_2);
        lbl.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        lbl.setTypeface(Typeface.create(Typeface.SANS_SERIF, 600, false));
        lbl.setMaxLines(1);
        LinearLayout.LayoutParams ll = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        ll.topMargin = Math.round(3 * dp);
        col.addView(lbl, ll);

        col.setOnClickListener(v -> onClick.run());
        col.setOnFocusChangeListener((v, has) -> {
            v.setScaleX(has ? 1.08f : 1f);
            v.setScaleY(has ? 1.08f : 1f);
            circle.setBackground(round(bg, 999f * dp, has ? CYAN_GLOW : 0, has ? Math.max(2, Math.round(2.5f * dp)) : 0));
            lbl.setTextColor(has ? INK : INK_2);
        });
        return col;
    }

    private static LinearLayout controllerLegend(MainActivity act, float dp) {
        LinearLayout bar = new LinearLayout(act);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER);
        String[][] hints = {{"A", "Play"}, {"X", "Options"}, {"Y", "Add"}, {"L1/R1", "Switch"}, {"Start", "Settings"}};
        for (int i = 0; i < hints.length; i++) {
            if (i > 0) bar.addView(spacer(act, Math.round(12 * dp)));
            TextView key = new TextView(act);
            key.setText(hints[i][0]);
            key.setTextColor(Color.WHITE);
            key.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
            key.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
            key.setBackground(round(INK, 6f * dp, 0, 0));
            int kh = Math.round(6 * dp), kv = Math.round(2 * dp);
            key.setPadding(kh, kv, kh, kv);
            bar.addView(key, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

            TextView val = new TextView(act);
            val.setText(hints[i][1]);
            val.setTextColor(INK_2);
            val.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
            val.setTypeface(Typeface.create(Typeface.SANS_SERIF, 600, false));
            LinearLayout.LayoutParams vl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            vl.leftMargin = Math.round(4 * dp);
            bar.addView(val, vl);
        }
        return bar;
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

    private static void focusRing(View v, int fill, float dp) {
        v.setOnFocusChangeListener((view, has) -> {
            view.setScaleX(has ? 1.05f : 1f);
            view.setScaleY(has ? 1.05f : 1f);
            view.setBackground(round(fill, 999f * dp, has ? CYAN_GLOW : HAIRLINE, has ? Math.max(2, Math.round(2.5f * dp)) : Math.max(1, Math.round(dp))));
        });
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
        return time + "  \u00b7  " + pct + "%";
    }

    private static GradientDrawable round(int fill, float radiusPx, int stroke, int strokePx) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(radiusPx);
        if (strokePx > 0) g.setStroke(strokePx, stroke);
        return g;
    }
}
