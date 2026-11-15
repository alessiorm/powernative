package dev.nxnative.android;

import android.app.Activity;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.LayerDrawable;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.CompoundButton;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;

/**
 * Isolated Switch-2-inspired Quick Menu styling for SidePanel: dark frosted glass container, rounded cyan focus ring,
 * pill tabs with L/R indicators, padded card-like controls, and a fixed controller legend footer.
 * Zero game/host logic lives here so upstream SidePanel merges stay small.
 */
final class Switch2PanelStyle {
    private Switch2PanelStyle() {}

    static final int CYAN = 0xFF00C2FF;
    private static final int SHEET_BG = 0xF0151A24;
    private static final int SHEET_STROKE = 0x38FFFFFF;
    private static final int TAB_TRACK_BG = 0xFF1E2634;
    private static final int CARD_BG = 0x16FFFFFF;
    private static final int OPTION_BG = 0x10FFFFFF;
    private static final int STOP_BG = 0x2AFF4D5A;
    private static final int INK_LIGHT = 0xFFF1F5F9;
    private static final int INK_MUTED = 0xFFA5B2C6;
    private static final int INK_ON_CYAN = 0xFF07131B;
    private static final String POLISHED_TAG = "s2_polished";

    static GradientDrawable round(int fill, float radiusPx, int stroke, int strokePx) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(radiusPx);
        if (strokePx > 0) g.setStroke(strokePx, stroke);
        return g;
    }

    static void styleSheet(LinearLayout sheet, float dp) {
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(SHEET_BG);
        float r = 22f * dp;
        bg.setCornerRadii(new float[] {r, r, 0, 0, 0, 0, r, r});
        bg.setStroke(Math.max(1, Math.round(1.2f * dp)), SHEET_STROKE);
        sheet.setBackground(bg);
        sheet.setElevation(14f * dp);
    }

    static LayerDrawable focusFrame(float dp) {
        GradientDrawable outer = round(0x2B00D0FF, 12f * dp, 0xFF00D4FF, Math.max(2, Math.round(2.5f * dp)));
        GradientDrawable inner = round(0, 10f * dp, 0xCCFFFFFF, Math.max(1, Math.round(dp)));
        LayerDrawable l = new LayerDrawable(new android.graphics.drawable.Drawable[] {outer, inner});
        int in = Math.round(2f * dp);
        l.setLayerInset(1, in, in, in, in);
        return l;
    }

    static void ensureVisible(View focused, float dp) {
        if (focused == null) return;
        focused.post(() -> {
            if (!focused.isAttachedToWindow()) return;
            int pad = Math.round(28 * dp);
            Rect r = new Rect(0, -pad, focused.getWidth(), focused.getHeight() + pad);
            focused.requestRectangleOnScreen(r, false);
        });
    }

    interface TabPick { void pick(int index); }

    static void buildTabBar(Activity act, LinearLayout tabs, String[] names, int active, int rowPx, float dp, TabPick onPick, Runnable onClose) {
        tabs.removeAllViews();
        tabs.setBackgroundColor(Color.TRANSPARENT);
        int pad = Math.round(10 * dp), gap = Math.round(4 * dp);
        tabs.setPadding(pad, Math.round(10 * dp), pad, Math.round(6 * dp));

        LinearLayout track = new LinearLayout(act);
        track.setOrientation(LinearLayout.HORIZONTAL);
        track.setGravity(Gravity.CENTER_VERTICAL);
        track.setBackground(round(TAB_TRACK_BG, 14f * dp, 0x22FFFFFF, Math.max(1, Math.round(dp))));
        track.setPadding(gap, gap, gap, gap);

        TextView lBadge = bumperBadge(act, "L1", dp);
        track.addView(lBadge, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        int h = Math.max(Math.round(38 * dp), rowPx - Math.round(8 * dp));
        for (int i = 0; i < names.length; i++) {
            final int k = i;
            boolean on = i == active;
            TextView t = new TextView(act);
            t.setText(names[i]);
            t.setGravity(Gravity.CENTER);
            t.setMaxLines(1);
            t.setSingleLine(true);
            t.setEllipsize(TextUtils.TruncateAt.END);
            t.setIncludeFontPadding(false);
            t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
            int hp = Math.round(4 * dp);
            t.setPadding(hp, 0, hp, 0);
            t.setTypeface(Typeface.create(Typeface.SANS_SERIF, on ? 700 : 500, false));
            t.setTextColor(on ? INK_ON_CYAN : INK_MUTED);
            t.setBackground(on ? round(CYAN, 10f * dp, 0, 0) : null);
            t.setSelected(on);
            t.setFocusable(true);
            t.setOnClickListener(v -> onPick.pick(k));
            t.setContentDescription(names[i] + " tab, " + (i + 1) + " of " + names.length + (on ? ", selected" : ""));
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, h, 1f);
            if (i > 0) lp.leftMargin = Math.round(2 * dp);
            track.addView(t, lp);
        }

        TextView rBadge = bumperBadge(act, "R1", dp);
        track.addView(rBadge, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        tabs.addView(track, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        TextView x = new TextView(act);
        x.setText("✕");
        x.setGravity(Gravity.CENTER);
        x.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        x.setTextColor(INK_LIGHT);
        x.setBackground(round(CARD_BG, 999f * dp, 0x26FFFFFF, Math.max(1, Math.round(dp))));
        x.setFocusable(true);
        x.setOnClickListener(v -> onClose.run());
        x.setContentDescription("Close the panel, back to the game");
        LinearLayout.LayoutParams xp = new LinearLayout.LayoutParams(h + gap * 2, h + gap * 2);
        xp.leftMargin = Math.round(8 * dp);
        tabs.addView(x, xp);
    }

    private static TextView bumperBadge(Activity act, String s, float dp) {
        TextView b = new TextView(act);
        b.setText(s);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        b.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        b.setTextColor(INK_MUTED);
        b.setBackground(round(0x1EFFFFFF, 6f * dp, 0, 0));
        int ph = Math.round(5 * dp), pv = Math.round(2 * dp);
        b.setPadding(ph, pv, ph, pv);
        b.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        return b;
    }

    static View footer(Activity act, float dp) {
        LinearLayout bar = new LinearLayout(act);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setBackgroundColor(0xEE0F131B);
        int ph = Math.round(14 * dp), pv = Math.round(8 * dp);
        bar.setPadding(ph, pv, ph, pv);
        String[][] hints = {{"L/R", "Tab"}, {"◀▶", "Step"}, {"A", "Select"}, {"B", "Close"}};
        for (int i = 0; i < hints.length; i++) {
            if (i > 0) {
                View sp = new View(act);
                bar.addView(sp, new LinearLayout.LayoutParams(Math.round(10 * dp), 1));
            }
            TextView key = new TextView(act);
            key.setText(hints[i][0]);
            key.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
            key.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
            key.setTextColor(INK_ON_CYAN);
            key.setBackground(round(0xFF9BE7FF, 6f * dp, 0, 0));
            int kh = Math.round(5 * dp), kv = Math.round(1.5f * dp);
            key.setPadding(kh, kv, kh, kv);
            bar.addView(key, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));

            TextView lbl = new TextView(act);
            lbl.setText(hints[i][1]);
            lbl.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
            lbl.setTextColor(INK_MUTED);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            lp.leftMargin = Math.round(4 * dp);
            bar.addView(lbl, lp);
        }
        return bar;
    }

    static void polishBox(LinearLayout box, float dp) {
        ColorStateList cyanTint = new ColorStateList(
                new int[][] {{android.R.attr.state_checked}, {}},
                new int[] {CYAN, INK_MUTED});
        int hp = Math.round(12 * dp), vp = Math.round(8 * dp), gap = Math.round(6 * dp);
        for (int i = 0; i < box.getChildCount(); i++) {
            polishChild(box.getChildAt(i), cyanTint, dp, hp, vp, gap);
        }
    }

    private static void polishChild(View v, ColorStateList cyanTint, float dp, int hp, int vp, int gap) {
        if (v instanceof ViewGroup && !(v instanceof SeekBar)) {
            if (v instanceof RadioGroup) {
                RadioGroup rg = (RadioGroup) v;
                if (!POLISHED_TAG.equals(rg.getTag()) && rg.getLayoutParams() instanceof ViewGroup.MarginLayoutParams) {
                    ViewGroup.MarginLayoutParams mp = (ViewGroup.MarginLayoutParams) rg.getLayoutParams();
                    mp.topMargin = Math.max(mp.topMargin, Math.round(4 * dp));
                    mp.bottomMargin = Math.max(mp.bottomMargin, Math.round(4 * dp));
                    rg.setTag(POLISHED_TAG);
                }
                for (int i = 0; i < rg.getChildCount(); i++) polishChild(rg.getChildAt(i), cyanTint, dp, hp, vp, Math.round(4 * dp));
                return;
            }
            ViewGroup vg = (ViewGroup) v;
            for (int i = 0; i < vg.getChildCount(); i++) polishChild(vg.getChildAt(i), cyanTint, dp, hp, vp, gap);
            return;
        }
        if (v instanceof SeekBar) {
            SeekBar sb = (SeekBar) v;
            sb.setProgressTintList(ColorStateList.valueOf(CYAN));
            sb.setThumbTintList(ColorStateList.valueOf(CYAN));
            sb.setBackground(round(OPTION_BG, 10f * dp, 0, 0));
            sb.setPadding(hp, vp, hp, vp);
            marginBottom(sb, gap);
            return;
        }
        if (v instanceof RadioButton || v instanceof CheckBox || v instanceof Switch) {
            CompoundButton cb = (CompoundButton) v;
            cb.setTextColor(INK_LIGHT);
            cb.setButtonTintList(cyanTint);
            cb.setBackground(round(OPTION_BG, 10f * dp, 0x18FFFFFF, Math.max(1, Math.round(dp))));
            cb.setPadding(hp, vp, hp, vp);
            marginBottom(cb, Math.round(4 * dp));
            return;
        }
        if (v instanceof Button) {
            Button b = (Button) v;
            String txt = b.getText() == null ? "" : b.getText().toString();
            boolean stop = txt.startsWith("Stop");
            b.setTextColor(stop ? 0xFFFFB4BA : INK_LIGHT);
            b.setBackground(round(stop ? STOP_BG : CARD_BG, 12f * dp, stop ? 0x55FF4D5A : 0x22FFFFFF, Math.max(1, Math.round(dp))));
            b.setStateListAnimator(null);
            b.setPadding(hp, vp, hp, vp);
            marginBottom(b, gap);
            return;
        }
        if (v instanceof TextView) {
            TextView tv = (TextView) v;
            boolean bold = tv.getTypeface() != null && tv.getTypeface().isBold();
            if (bold) {
                tv.setTextColor(0xFF6AE0FF);
                tv.setLetterSpacing(0.03f);
                if (tv.getPaddingBottom() == 0) tv.setPadding(Math.round(2 * dp), tv.getPaddingTop(), 0, Math.round(6 * dp));
            } else {
                tv.setTextColor(INK_MUTED);
                if (tv.getPaddingLeft() == 0) tv.setPadding(Math.round(4 * dp), Math.round(2 * dp), Math.round(4 * dp), Math.round(6 * dp));
            }
        }
    }

    private static void marginBottom(View v, int px) {
        if (POLISHED_TAG.equals(v.getTag())) return;
        ViewGroup.LayoutParams p = v.getLayoutParams();
        if (p instanceof ViewGroup.MarginLayoutParams) {
            ((ViewGroup.MarginLayoutParams) p).bottomMargin = Math.max(((ViewGroup.MarginLayoutParams) p).bottomMargin, px);
        }
        v.setTag(POLISHED_TAG);
    }
}
