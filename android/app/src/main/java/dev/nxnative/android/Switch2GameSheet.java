package dev.nxnative.android;

import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Outline;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.graphics.drawable.StateListDrawable;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewOutlineProvider;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * The game sheet of the Switch 2 Home: a tap / A on a selected tile opens a card over Home (cover, title, status) with
 * Play, Game settings, Saves and Data & storage, instead of starting the game at once. B, Back or a tap outside closes it.
 * While it is open the views behind it take no focus, so a controller's D-pad stays in the sheet.
 */
final class Switch2GameSheet {
    private Switch2GameSheet() {}

    private static final int SCRIM = 0x8C0B1220;
    private static final int CARD = 0xFFFFFFFF;
    private static final int ROW = 0xFFF2F4F8;
    private static final int HAIRLINE = 0x16000000;
    private static final int RED = 0xFFE60012;
    private static final int CYAN = 0xFF00C2FF;
    private static final int INK = 0xFF1F242D;
    private static final int INK_2 = 0xFF667080;
    private static final int TAG_SHEET = 0x52020002;

    /** One open sheet per activity: the scrim, and the focusability its siblings had */
    private static final class Open {
        FrameLayout host;
        View scrim;
        View[] blocked;
        int[] was;
        View returnFocus;
    }

    static boolean isOpen(MainActivity act) { return open(act) != null; }

    private static Open open(MainActivity act) {
        Object t = act.getWindow().getDecorView().getTag(TAG_SHEET);
        return t instanceof Open ? (Open) t : null;
    }

    /**
     * Opens the sheet for a game. play: the tile's primary action (its label and whether it is enabled follow the launcher's check:
     * OK to start, or Prepare / disabled while the pack is not ready); status: the tile's status line; cover: the tile's art, or null
     */
    static void show(MainActivity act, FrameLayout host, Game g, Ui.Action play, CharSequence status, Drawable cover, View returnFocus) {
        if (isOpen(act)) return;
        float dp = act.getResources().getDisplayMetrics().density;
        boolean landscape = act.getResources().getConfiguration().screenWidthDp >= 600;
        boolean hasProfile = Profile.missing(g.titleId, g.name) == null;

        FrameLayout scrim = new FrameLayout(act);
        scrim.setBackgroundColor(SCRIM);
        scrim.setClickable(true);
        scrim.setOnClickListener(v -> close(act));

        LinearLayout card = new LinearLayout(act);
        card.setOrientation(landscape ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
        card.setGravity(landscape ? Gravity.TOP : Gravity.CENTER_HORIZONTAL);
        card.setBackground(round(CARD, 24f * dp, 0, 0));
        card.setElevation(18f * dp);
        card.setClickable(true);   // a tap on the card itself does not reach the scrim
        int pad = Math.round(22 * dp);
        card.setPadding(pad, pad, pad, Math.round(16 * dp));

        // Cover: the tile's art, else the title's first letter on the tile blue
        int coverDp = landscape ? 176 : 132;
        View art = coverView(act, g, cover, coverDp, dp);
        LinearLayout.LayoutParams artLp = new LinearLayout.LayoutParams(Math.round(coverDp * dp), Math.round(coverDp * dp));
        card.addView(art, artLp);

        LinearLayout col = new LinearLayout(act);
        col.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams colLp = landscape
                ? new LinearLayout.LayoutParams(Math.round(300 * dp), ViewGroup.LayoutParams.WRAP_CONTENT)
                : new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        if (landscape) colLp.leftMargin = Math.round(22 * dp);
        else colLp.topMargin = Math.round(14 * dp);
        card.addView(col, colLp);

        TextView title = new TextView(act);
        title.setText(g.name);
        title.setTextColor(INK);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        title.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        title.setMaxLines(2);
        title.setEllipsize(TextUtils.TruncateAt.END);
        title.setGravity(landscape ? Gravity.START : Gravity.CENTER_HORIZONTAL);
        col.addView(title, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        if (status != null && status.length() > 0) {
            TextView st = new TextView(act);
            st.setText(status);
            st.setTextColor(INK_2);
            st.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            st.setMaxLines(2);
            st.setEllipsize(TextUtils.TruncateAt.END);
            st.setGravity(landscape ? Gravity.START : Gravity.CENTER_HORIZONTAL);
            LinearLayout.LayoutParams sl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            sl.topMargin = Math.round(3 * dp);
            col.addView(st, sl);
        }

        LinearLayout list = new LinearLayout(act);
        list.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams ll = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        ll.topMargin = Math.round(16 * dp);
        col.addView(list, ll);

        String playText = play.label.getText() == null ? "" : play.label.getText().toString().trim();
        boolean isStart = playText.isEmpty() || playText.equalsIgnoreCase("OK") || playText.equalsIgnoreCase("Play") || playText.equalsIgnoreCase("Start");
        View playRow = row(act, "▶", isStart ? "Play" : playText, true, play.isEnabled(), dp, () -> { close(act); play.performClick(); });
        list.addView(playRow);
        View first = play.isEnabled() ? playRow : null;
        if (hasProfile) {
            View s = row(act, "⚙", "Game settings", false, true, dp, () -> { close(act); GameSettings.openAt(act, g, GameSettings.PERFORMANCE); });
            list.addView(s, gap(dp));
            if (first == null) first = s;
        }
        View saves = row(act, "💾", "Saves", false, true, dp, () -> { close(act); GameSettings.openAt(act, g, GameSettings.SAVES); });
        list.addView(saves, gap(dp));
        if (first == null) first = saves;
        list.addView(row(act, "🗂", "Data & storage", false, true, dp, () -> { close(act); GameSettings.openAt(act, g, GameSettings.STORAGE); }), gap(dp));

        LinearLayout legend = new LinearLayout(act);
        legend.setOrientation(LinearLayout.HORIZONTAL);
        legend.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
        legend.addView(prompt(act, "B", "Back", dp, () -> close(act)));
        View ok = prompt(act, "A", "OK", dp, null);
        LinearLayout.LayoutParams okLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        okLp.leftMargin = Math.round(14 * dp);
        legend.addView(ok, okLp);
        LinearLayout.LayoutParams lgLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lgLp.topMargin = Math.round(14 * dp);
        col.addView(legend, lgLp);

        int margin = Math.round(16 * dp);
        FrameLayout.LayoutParams cLp = new FrameLayout.LayoutParams(landscape ? ViewGroup.LayoutParams.WRAP_CONTENT : ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER);
        cLp.setMargins(margin, margin, margin, margin);
        scrim.addView(card, cLp);

        // Keep the D-pad in the sheet: the views behind take no focus while it is open
        Open o = new Open();
        o.host = host;
        o.scrim = scrim;
        o.returnFocus = returnFocus;
        int n = host.getChildCount();
        o.blocked = new View[n];
        o.was = new int[n];
        for (int i = 0; i < n; i++) {
            View c = host.getChildAt(i);
            o.blocked[i] = c;
            if (c instanceof ViewGroup) {
                o.was[i] = ((ViewGroup) c).getDescendantFocusability();
                ((ViewGroup) c).setDescendantFocusability(ViewGroup.FOCUS_BLOCK_DESCENDANTS);
            }
        }
        act.getWindow().getDecorView().setTag(TAG_SHEET, o);
        host.addView(scrim, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        scrim.setAlpha(0f);
        scrim.animate().alpha(1f).setDuration(140).start();
        card.setScaleX(0.96f);
        card.setScaleY(0.96f);
        card.animate().scaleX(1f).scaleY(1f).setDuration(160).start();

        final View focusFirst = first;
        if (focusFirst != null && !host.isInTouchMode()) focusFirst.post(focusFirst::requestFocus);
    }

    /** Closes the sheet when one is open; true when it did (B and Back use that) */
    static boolean close(MainActivity act) {
        Open o = open(act);
        if (o == null) return false;
        act.getWindow().getDecorView().setTag(TAG_SHEET, null);
        for (int i = 0; i < o.blocked.length; i++) if (o.blocked[i] instanceof ViewGroup) ((ViewGroup) o.blocked[i]).setDescendantFocusability(o.was[i]);
        if (o.scrim.getParent() == o.host) o.host.removeView(o.scrim);
        if (o.returnFocus != null && o.returnFocus.isAttachedToWindow() && !o.returnFocus.isInTouchMode()) o.returnFocus.requestFocus();
        return true;
    }

    private static LinearLayout.LayoutParams gap(float dp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = Math.round(8 * dp);
        return lp;
    }

    private static View coverView(MainActivity act, Game g, Drawable cover, int sizeDp, float dp) {
        if (cover != null) {
            ImageView iv = new ImageView(act);
            Drawable.ConstantState cs = cover.getConstantState();
            iv.setImageDrawable(cs != null ? cs.newDrawable(act.getResources()) : cover);
            iv.setScaleType(ImageView.ScaleType.CENTER_CROP);
            iv.setBackground(round(ROW, 18f * dp, 0, 0));
            iv.setOutlineProvider(new ViewOutlineProvider() {
                @Override public void getOutline(View v, Outline o) { o.setRoundRect(0, 0, v.getWidth(), v.getHeight(), 18f * dp); }
            });
            iv.setClipToOutline(true);
            iv.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            return iv;
        }
        TextView t = Ui.tile(act, g.name, sizeDp);
        t.setBackground(round(0xFF2896E8, 18f * dp, 0, 0));
        t.setTextColor(Color.WHITE);
        return t;
    }

    /** One action row: a glyph, a label; the primary one (Play) is the red pill. Focus: the cyan ring of Home's tiles */
    private static View row(MainActivity act, String glyph, String label, boolean primary, boolean enabled, float dp, Runnable onClick) {
        LinearLayout r = new LinearLayout(act);
        r.setOrientation(LinearLayout.HORIZONTAL);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setMinimumHeight(Math.round(52 * dp));
        int ph = Math.round(16 * dp);
        r.setPadding(ph, 0, ph, 0);
        r.setFocusable(enabled);
        r.setClickable(enabled);
        r.setDefaultFocusHighlightEnabled(false);
        r.setEnabled(enabled);
        r.setAlpha(enabled ? 1f : 0.45f);
        int fill = primary ? RED : ROW;
        int ink = primary ? Color.WHITE : INK;
        r.setBackground(rowBg(fill, dp));
        r.setContentDescription(label);
        if (enabled) r.setOnClickListener(v -> onClick.run());
        r.setOnFocusChangeListener((v, has) -> {
            v.animate().scaleX(has ? 1.02f : 1f).scaleY(has ? 1.02f : 1f).setDuration(90).start();
        });

        TextView icon = new TextView(act);
        icon.setText(glyph);
        icon.setTextColor(ink);
        icon.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        icon.setGravity(Gravity.CENTER);
        icon.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        r.addView(icon, new LinearLayout.LayoutParams(Math.round(26 * dp), ViewGroup.LayoutParams.WRAP_CONTENT));

        TextView t = new TextView(act);
        t.setText(label);
        t.setTextColor(ink);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        t.setTypeface(Typeface.create(Typeface.SANS_SERIF, primary ? 700 : 600, false));
        t.setMaxLines(1);
        t.setEllipsize(TextUtils.TruncateAt.END);
        LinearLayout.LayoutParams tl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        tl.leftMargin = Math.round(10 * dp);
        r.addView(t, tl);

        if (!primary) {
            TextView chev = new TextView(act);
            chev.setText("›");
            chev.setTextColor(INK_2);
            chev.setTextSize(TypedValue.COMPLEX_UNIT_SP, 22);
            chev.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            r.addView(chev);
        }
        return r;
    }

    private static Drawable rowBg(int fill, float dp) {
        float rad = 14f * dp;
        int ring = Math.max(2, Math.round(3f * dp));
        StateListDrawable sd = new StateListDrawable();
        sd.addState(new int[] {android.R.attr.state_focused}, round(fill, rad, CYAN, ring));
        GradientDrawable norm = round(fill, rad, fill == RED ? 0 : HAIRLINE, fill == RED ? 0 : Math.max(1, Math.round(dp)));
        sd.addState(new int[] {}, new RippleDrawable(ColorStateList.valueOf(fill == RED ? 0x33FFFFFF : 0x2200C2FF), norm, round(Color.BLACK, rad, 0, 0)));
        return sd;
    }

    private static View prompt(MainActivity act, String badge, String label, float dp, Runnable onClick) {
        LinearLayout item = new LinearLayout(act);
        item.setOrientation(LinearLayout.HORIZONTAL);
        item.setGravity(Gravity.CENTER_VERTICAL);
        item.setFocusable(false);
        if (onClick != null) { item.setClickable(true); item.setOnClickListener(v -> onClick.run()); }
        TextView b = new TextView(act);
        b.setText(badge);
        b.setTextColor(Color.WHITE);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        b.setTypeface(Typeface.create(Typeface.SANS_SERIF, 800, false));
        b.setGravity(Gravity.CENTER);
        b.setBackground(round(INK, 999f * dp, 0, 0));
        int h = Math.round(18 * dp);
        b.setMinimumWidth(h);
        b.setPadding(Math.round(6 * dp), 0, Math.round(6 * dp), 0);
        item.addView(b, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, h));
        TextView l = new TextView(act);
        l.setText(label);
        l.setTextColor(INK_2);
        l.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        l.setTypeface(Typeface.create(Typeface.SANS_SERIF, 600, false));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.leftMargin = Math.round(6 * dp);
        item.addView(l, lp);
        return item;
    }

    private static GradientDrawable round(int fill, float radius, int stroke, int strokePx) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(radius);
        if (strokePx > 0) d.setStroke(strokePx, stroke);
        return d;
    }
}
