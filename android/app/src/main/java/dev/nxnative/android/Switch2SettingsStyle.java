package dev.nxnative.android;

import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.graphics.drawable.StateListDrawable;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.ImageButton;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;

/**
 * Restyles Settings and GameSettings pages in the Nintendo Switch 2 Light aesthetic
 * when Prefs.switch2Ui is enabled, keeping MainActivity and GameSettings merge-safe.
 */
final class Switch2SettingsStyle {
    private Switch2SettingsStyle() {}

    static final int BG_CANVAS = 0xFFF3F5F9;
    static final int CARD_WHITE = 0xFFFFFFFF;
    static final int PILL_TRACK = 0xFFE6EAF2;
    static final int HAIRLINE = 0x16000000;
    static final int INK = 0xFF1F242D;
    static final int INK_MUTED = 0xFF667080;
    static final int BLUE = 0xFF1B7EC2;
    static final int CYAN = 0xFF00C2FF;
    static final int RED = 0xFFE60012;

    static void apply(MainActivity act, FrameLayout frame, LinearLayout content) {
        float dp = act.getResources().getDisplayMetrics().density;
        frame.setBackgroundColor(BG_CANVAS);
        act.getWindow().getDecorView().setBackgroundColor(BG_CANVAS);   // the strip under the status bar (else the banana theme's colour)
        content.setBackgroundColor(Color.TRANSPARENT);
        int extraBottom = Math.round(52 * dp);
        content.setPadding(content.getPaddingLeft(), content.getPaddingTop(), content.getPaddingRight(), content.getPaddingBottom() + extraBottom);
        restyleTree(content, dp, 0);
        addFooterLegend(act, frame, dp);
    }

    private static void restyleTree(View v, float dp, int depth) {
        if (v == null) return;
        if (v instanceof Switch) {
            styleSwitch((Switch) v);
            return;
        }
        if (v instanceof Button) {
            styleButton((Button) v, dp);
            return;
        }
        if (v instanceof ImageButton || v instanceof ImageView && v.isClickable()) {   // Ui.back / Ui.iconButton are clickable ImageViews
            styleIconButton((ImageView) v, dp);
            return;
        }
        if (v instanceof TextView && !(v instanceof Button)) {
            styleText((TextView) v, dp);
            return;
        }
        if (v instanceof ViewGroup) {
            ViewGroup g = (ViewGroup) v;
            styleContainer(g, dp, depth);
            for (int i = 0; i < g.getChildCount(); i++) {
                View child = g.getChildAt(i);
                ViewGroup.LayoutParams lp = child.getLayoutParams();
                if (lp != null && lp.height > 0 && lp.height <= Math.round(2 * dp) && !(child instanceof ViewGroup)) {
                    child.setBackgroundColor(0x12000000);
                } else {
                    restyleTree(child, dp, depth + 1);
                }
            }
        }
    }

    private static void styleContainer(ViewGroup g, float dp, int depth) {
        if (g instanceof ScrollView || g instanceof HorizontalScrollView) return;
        if (g.isFocusable() && g.isClickable()) {
            g.setBackground(focusRowBg(dp));
            return;
        }
        if (g.getBackground() != null && depth >= 1) {
            boolean isTabTrack = g instanceof LinearLayout && ((LinearLayout) g).getOrientation() == LinearLayout.HORIZONTAL && g.getChildCount() >= 2;
            if (isTabTrack) {
                g.setBackground(round(PILL_TRACK, 14f * dp, HAIRLINE, Math.max(1, Math.round(dp))));
            } else {
                g.setBackground(round(CARD_WHITE, 16f * dp, HAIRLINE, Math.max(1, Math.round(dp))));
                g.setElevation(2f * dp);
            }
        }
    }

    private static void styleText(TextView t, float dp) {
        if (t.isAllCaps()) {
            t.setTextColor(BLUE);
            t.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
            return;
        }
        if (t.isFocusable() && t.isClickable() && t.getParent() instanceof LinearLayout) {
            LinearLayout parent = (LinearLayout) t.getParent();
            if (parent.getOrientation() == LinearLayout.HORIZONTAL) {
                boolean selected = t.isSelected();   // Ui.Segmented marks its pick; every item has a background (ripple or fill)
                t.setBackground(tabItemBg(dp, selected));
                t.setTextColor(selected ? BLUE : INK_MUTED);
                return;
            }
        }
        int cur = t.getCurrentTextColor();
        if (cur == Color.TRANSPARENT || cur == Color.WHITE) return;
        float sp = t.getTextSize() / t.getResources().getDisplayMetrics().scaledDensity;
        if (sp <= 13.5f && t.getTypeface() != null && !t.getTypeface().isBold()) {
            t.setTextColor(INK_MUTED);
        } else if (t.getBackground() != null) {
            t.setBackground(round(PILL_TRACK, 999f, 0, 0));
            t.setTextColor(INK);
        } else {
            t.setTextColor(INK);
        }
    }

    private static void styleButton(Button b, float dp) {
        String label = b.getText() == null ? "" : b.getText().toString().trim();
        boolean isPrimary = label.equalsIgnoreCase("Play") || label.equalsIgnoreCase("Start") || label.equalsIgnoreCase("Allow") || label.equalsIgnoreCase("Prepare");
        boolean isQuiet = b.getBackground() == null || (b.getBackground() instanceof RippleDrawable && b.getPaddingTop() < Math.round(6 * dp));
        if (isPrimary) {
            b.setBackground(focusButtonBg(RED, 14f * dp, dp));
            b.setTextColor(Color.WHITE);
        } else if (isQuiet) {
            b.setBackground(focusRowBg(dp));
            b.setTextColor(BLUE);
        } else {
            b.setBackground(focusButtonBg(PILL_TRACK, 14f * dp, dp));
            b.setTextColor(INK);
        }
    }

    private static void styleIconButton(ImageView b, float dp) {
        b.setBackground(focusButtonBg(CARD_WHITE, 14f * dp, dp));
        b.setColorFilter(INK);
    }

    private static void styleSwitch(Switch s) {
        int[][] states = new int[][] {new int[] {android.R.attr.state_checked}, new int[] {}};
        s.setThumbTintList(new ColorStateList(states, new int[] {Color.WHITE, Color.WHITE}));
        s.setTrackTintList(new ColorStateList(states, new int[] {CYAN, 0xFFCBD5E1}));
    }

    private static StateListDrawable focusRowBg(float dp) {
        StateListDrawable sd = new StateListDrawable();
        GradientDrawable foc = round(0x1600C2FF, 12f * dp, CYAN, Math.max(2, Math.round(2.5f * dp)));
        sd.addState(new int[] {android.R.attr.state_focused}, foc);
        sd.addState(new int[] {}, new RippleDrawable(ColorStateList.valueOf(0x2200C2FF), new ColorDrawable(Color.TRANSPARENT), round(Color.BLACK, 12f * dp, 0, 0)));
        return sd;
    }

    private static StateListDrawable focusButtonBg(int fill, float radius, float dp) {
        StateListDrawable sd = new StateListDrawable();
        GradientDrawable foc = round(fill, radius, CYAN, Math.max(2, Math.round(2.5f * dp)));
        GradientDrawable norm = round(fill, radius, HAIRLINE, Math.max(1, Math.round(dp)));
        sd.addState(new int[] {android.R.attr.state_focused}, foc);
        sd.addState(new int[] {}, new RippleDrawable(ColorStateList.valueOf(0x2200C2FF), norm, round(Color.BLACK, radius, 0, 0)));
        return sd;
    }

    private static StateListDrawable tabItemBg(float dp, boolean selected) {
        StateListDrawable sd = new StateListDrawable();
        int fill = selected ? CARD_WHITE : Color.TRANSPARENT;
        sd.addState(new int[] {android.R.attr.state_focused}, round(fill, 10f * dp, CYAN, Math.max(2, Math.round(2f * dp))));
        sd.addState(new int[] {}, round(fill, 10f * dp, selected ? HAIRLINE : 0, selected ? Math.max(1, Math.round(dp)) : 0));
        return sd;
    }

    private static void addFooterLegend(MainActivity act, FrameLayout frame, float dp) {
        LinearLayout bar = new LinearLayout(act);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER);
        bar.setBackgroundColor(0xEBFFFFFF);
        bar.setElevation(8f * dp);
        int padH = Math.round(16 * dp), padV = Math.round(8 * dp);
        bar.setPadding(padH, padV, padH, padV);

        String[][] items = {{"A", "OK"}, {"B", "Back"}, {"L / R", "Tabs"}};
        for (int i = 0; i < items.length; i++) {
            if (i > 0) {
                View sp = new View(act);
                bar.addView(sp, new LinearLayout.LayoutParams(Math.round(18 * dp), 1));
            }
            TextView badge = new TextView(act);
            badge.setText(items[i][0]);
            badge.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
            badge.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
            badge.setTextColor(INK);
            badge.setBackground(round(PILL_TRACK, 999f, HAIRLINE, Math.max(1, Math.round(dp))));
            badge.setPadding(Math.round(8 * dp), Math.round(2 * dp), Math.round(8 * dp), Math.round(2 * dp));
            bar.addView(badge);

            TextView lbl = new TextView(act);
            lbl.setText(items[i][1]);
            lbl.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
            lbl.setTextColor(INK_MUTED);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.leftMargin = Math.round(6 * dp);
            bar.addView(lbl, lp);
        }

        bar.setOnApplyWindowInsetsListener((v, in) -> {   // above the gesture / navigation bar, not under it
            android.graphics.Insets i = in.getInsets(android.view.WindowInsets.Type.systemBars());
            v.setPadding(padH + i.left, padV, padH + i.right, padV + i.bottom);
            return in;
        });
        FrameLayout.LayoutParams fl = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM);
        frame.addView(bar, fl);
        bar.requestApplyInsets();
    }

    private static GradientDrawable round(int fill, float radiusPx, int stroke, int strokePx) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(radiusPx);
        if (strokePx > 0) g.setStroke(strokePx, stroke);
        return g;
    }
}
