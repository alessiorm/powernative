package dev.nxnative.android;

import android.animation.ValueAnimator;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Insets;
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
import android.view.WindowInsets;
import android.view.animation.DecelerateInterpolator;
import android.view.animation.OvershootInterpolator;
import android.view.animation.PathInterpolator;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * The game sheet of the Switch 2 Home: a tap / A on a selected tile slides a sheet up from the bottom (cover, title, status) with
 * Play, Game settings, Saves and Data & storage, instead of starting the game at once; Home steps back behind it. B, Back or a tap
 * outside closes it. While it is open the views behind it take no focus, so a controller's D-pad stays in the sheet.
 * Play zooms the cover to the whole screen, fades to black and then starts the game.
 */
final class Switch2GameSheet {
    private Switch2GameSheet() {}

    private static final int TAG_SHEET = 0x52020002;

    /** One open sheet per activity: the scrim, its card, and the focusability its siblings had */
    private static final class Open {
        FrameLayout host;
        View scrim;
        View card;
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
    static void show(MainActivity act, FrameLayout host, Game g, Ui.Action play, CharSequence status, Drawable cover, View returnFocus, Switch2Home.Pal P) {
        if (isOpen(act)) return;
        float dp = act.getResources().getDisplayMetrics().density;
        int sw = act.getResources().getConfiguration().screenWidthDp, sh = act.getResources().getConfiguration().screenHeightDp;
        boolean landscape = sw >= 600;
        boolean hasProfile = Profile.missing(g.titleId, g.name) == null;
        boolean anim = ValueAnimator.areAnimatorsEnabled();

        FrameLayout scrim = new FrameLayout(act);
        scrim.setBackgroundColor(P.scrim);
        scrim.setClickable(true);
        scrim.setOnClickListener(v -> close(act));

        LinearLayout card = new LinearLayout(act);
        card.setOrientation(landscape ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
        card.setGravity(landscape ? Gravity.TOP : Gravity.CENTER_HORIZONTAL);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(P.card);
        float r = 30f * dp;
        bg.setCornerRadii(new float[] {r, r, r, r, 0, 0, 0, 0});
        card.setBackground(bg);
        card.setElevation(18f * dp);
        card.setClickable(true);   // a tap on the card itself does not reach the scrim
        int padX = Math.round(26 * dp), padT = Math.round(24 * dp), padB = Math.round(14 * dp);
        card.setPadding(padX, padT, padX, padB);
        card.setOnApplyWindowInsetsListener((v, in) -> {   // the sheet runs under the navigation bar; its content stays above it
            Insets i = in.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            v.setPadding(padX, padT, padX, padB + i.bottom);
            return in;
        });

        // Cover: the tile's art, else the title's first letter on the tile blue
        int coverDp = landscape ? Math.max(120, Math.min(196, sh - 170)) : 140;
        View art = coverView(act, g, cover, coverDp, dp);
        card.addView(art, new LinearLayout.LayoutParams(Math.round(coverDp * dp), Math.round(coverDp * dp)));

        LinearLayout col = new LinearLayout(act);
        col.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams colLp = landscape
                ? new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                : new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        if (landscape) colLp.leftMargin = Math.round(26 * dp);
        else colLp.topMargin = Math.round(14 * dp);
        card.addView(col, colLp);

        String playText = play.label.getText() == null ? "" : play.label.getText().toString().trim();
        boolean isStart = playText.isEmpty() || playText.equalsIgnoreCase("OK") || playText.equals(Tx.s(R.string.common_play)) || playText.equalsIgnoreCase("Start");

        if (status != null && status.length() > 0) {
            View pill = pill(act, P, status, isStart && play.isEnabled() ? 0xFF21B35B : 0xFFF2A516, dp);
            LinearLayout.LayoutParams pl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            pl.gravity = landscape ? Gravity.START : Gravity.CENTER_HORIZONTAL;
            col.addView(pill, pl);
        }

        TextView title = new TextView(act);
        title.setText(g.name);
        title.setTextColor(P.ink);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 24);
        title.setTypeface(Typeface.create(Typeface.SANS_SERIF, 700, false));
        title.setMaxLines(2);
        title.setEllipsize(TextUtils.TruncateAt.END);
        title.setGravity(landscape ? Gravity.START : Gravity.CENTER_HORIZONTAL);
        LinearLayout.LayoutParams tl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        tl.topMargin = Math.round(6 * dp);
        col.addView(title, tl);

        View playRow = row(act, P, Switch2Icons.PLAY, isStart ? Tx.s(R.string.common_play) : playText, true, play.isEnabled(), dp, () -> {
            if (isStart && cover != null && ValueAnimator.areAnimatorsEnabled()) zoomStart(act, host, art, cover, play::performClick);
            else { close(act); play.performClick(); }
        });
        LinearLayout.LayoutParams prl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Math.round(54 * dp));
        prl.topMargin = Math.round(16 * dp);
        col.addView(playRow, prl);
        View first = play.isEnabled() ? playRow : null;

        LinearLayout opts = new LinearLayout(act);
        opts.setOrientation(landscape ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
        LinearLayout.LayoutParams ol = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        ol.topMargin = Math.round(10 * dp);
        col.addView(opts, ol);
        if (hasProfile) {
            View s = row(act, P, Switch2Icons.SLIDERS, Tx.s(R.string.home_options), false, true, dp, () -> { close(act); GameSettings.openAt(act, g, GameSettings.PICTURE); });
            opts.addView(s, optParams(opts, landscape, dp));
            if (first == null) first = s;
        }
        View saves = row(act, P, Switch2Icons.SAVE, Tx.s(R.string.game_saves), false, true, dp, () -> { close(act); GameSettings.openAt(act, g, GameSettings.SAVES); });
        opts.addView(saves, optParams(opts, landscape, dp));
        if (first == null) first = saves;
        opts.addView(row(act, P, Switch2Icons.STORAGE, Tx.s(R.string.settings_storage), false, true, dp, () -> { close(act); GameSettings.openAt(act, g, GameSettings.STORAGE); }), optParams(opts, landscape, dp));

        LinearLayout legend = new LinearLayout(act);
        legend.setOrientation(LinearLayout.HORIZONTAL);
        legend.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
        legend.addView(Switch2Home.promptChip(act, P, "B", Tx.s(R.string.common_back), dp, () -> close(act)));
        View ok = Switch2Home.promptChip(act, P, "A", "OK", dp, null);
        LinearLayout.LayoutParams okLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        okLp.leftMargin = Math.round(14 * dp);
        legend.addView(ok, okLp);
        LinearLayout.LayoutParams lgLp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lgLp.topMargin = Math.round(12 * dp);
        col.addView(legend, lgLp);

        FrameLayout.LayoutParams cLp = new FrameLayout.LayoutParams(
                landscape ? Math.round(Math.min(sw - 32, 792) * dp) : ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        scrim.addView(card, cLp);

        // Keep the D-pad in the sheet: the views behind take no focus while it is open
        Open o = new Open();
        o.host = host;
        o.scrim = scrim;
        o.card = card;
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
        scrim.requestApplyInsets();

        if (anim) {
            // Home steps back, the scrim fades in, the sheet slides up and its rows follow one after another
            for (View b : o.blocked) b.animate().scaleX(0.965f).scaleY(0.965f).translationY(-8 * dp).setStartDelay(0).setDuration(300).setInterpolator(new DecelerateInterpolator(1.6f)).start();
            scrim.setAlpha(0f);
            scrim.animate().alpha(1f).setDuration(240).start();
            card.setTranslationY(sh * dp);
            card.post(() -> {
                card.setTranslationY(card.getHeight());
                card.animate().translationY(0).setDuration(340).setInterpolator(new OvershootInterpolator(0.7f)).start();
            });
            for (int i = 0; i < col.getChildCount(); i++) {
                View c = col.getChildAt(i);
                c.setAlpha(0f);
                c.setTranslationY(10 * dp);
                c.animate().alpha(1f).translationY(0).setStartDelay(90 + 30L * i).setDuration(280).setInterpolator(new DecelerateInterpolator(1.6f)).start();
            }
        }

        final View focusFirst = first;
        if (focusFirst != null && !host.isInTouchMode()) focusFirst.post(focusFirst::requestFocus);
    }

    private static LinearLayout.LayoutParams optParams(LinearLayout opts, boolean landscape, float dp) {
        LinearLayout.LayoutParams lp = landscape
                ? new LinearLayout.LayoutParams(0, Math.round(56 * dp), 1f)
                : new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Math.round(52 * dp));
        if (opts.getChildCount() > 0) {
            if (landscape) lp.leftMargin = Math.round(10 * dp);
            else lp.topMargin = Math.round(8 * dp);
        }
        return lp;
    }

    /** Closes the sheet when one is open; true when it did (B and Back use that) */
    static boolean close(MainActivity act) {
        Open o = open(act);
        if (o == null) return false;
        act.getWindow().getDecorView().setTag(TAG_SHEET, null);
        for (int i = 0; i < o.blocked.length; i++) if (o.blocked[i] instanceof ViewGroup) ((ViewGroup) o.blocked[i]).setDescendantFocusability(o.was[i]);
        boolean anim = ValueAnimator.areAnimatorsEnabled() && o.scrim.isAttachedToWindow();
        for (View b : o.blocked) {
            if (anim) b.animate().scaleX(1f).scaleY(1f).translationY(0).setStartDelay(0).setDuration(260).setInterpolator(new DecelerateInterpolator(1.6f)).start();
            else { b.animate().cancel(); b.setScaleX(1f); b.setScaleY(1f); b.setTranslationY(0); }
        }
        if (anim) {
            o.scrim.setClickable(false);
            o.card.animate().translationY(o.card.getHeight()).setDuration(220).setInterpolator(new DecelerateInterpolator()).start();
            o.scrim.animate().alpha(0f).setDuration(220).withEndAction(() -> { if (o.scrim.getParent() == o.host) o.host.removeView(o.scrim); }).start();
        } else if (o.scrim.getParent() == o.host) o.host.removeView(o.scrim);
        if (o.returnFocus != null && o.returnFocus.isAttachedToWindow() && !o.returnFocus.isInTouchMode()) o.returnFocus.requestFocus();
        return true;
    }

    /** Play: the cover grows from the sheet to the whole screen, the screen fades to black, then the game starts; the overlay goes once the game is up */
    private static void zoomStart(MainActivity act, FrameLayout host, View art, Drawable cover, Runnable start) {
        float dp = act.getResources().getDisplayMetrics().density;
        int[] hl = new int[2], al = new int[2];
        host.getLocationInWindow(hl);
        art.getLocationInWindow(al);
        int w = art.getWidth();
        ImageView iv = new ImageView(act);
        Drawable.ConstantState cs = cover.getConstantState();
        iv.setImageDrawable(cs != null ? cs.newDrawable(act.getResources()) : cover);
        iv.setScaleType(ImageView.ScaleType.CENTER_CROP);
        iv.setOutlineProvider(new ViewOutlineProvider() {
            @Override public void getOutline(View v, Outline o) { o.setRoundRect(0, 0, v.getWidth(), v.getHeight(), 18f * dp); }
        });
        iv.setClipToOutline(true);
        iv.setElevation(30 * dp);
        View black = new View(act);
        black.setBackgroundColor(Color.BLACK);
        black.setAlpha(0f);
        black.setElevation(31 * dp);
        close(act);
        host.addView(iv, new FrameLayout.LayoutParams(w, art.getHeight()));
        host.addView(black, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        iv.setX(al[0] - hl[0]);
        iv.setY(al[1] - hl[1]);
        iv.setPivotX(0);
        iv.setPivotY(0);
        int side = Math.max(host.getWidth(), host.getHeight());
        float s = side / (float) Math.max(1, w);
        iv.animate().x((host.getWidth() - side) / 2f).y((host.getHeight() - side) / 2f).scaleX(s).scaleY(s)
                .setDuration(460).setInterpolator(new PathInterpolator(0.6f, 0f, 0.2f, 1f)).start();
        black.animate().alpha(1f).setStartDelay(345).setDuration(260).withEndAction(() -> {
            start.run();
            host.postDelayed(() -> { host.removeView(iv); host.removeView(black); }, 900);
        }).start();
    }

    private static View coverView(MainActivity act, Game g, Drawable cover, int sizeDp, float dp) {
        if (cover != null) {
            ImageView iv = new ImageView(act);
            Drawable.ConstantState cs = cover.getConstantState();
            iv.setImageDrawable(cs != null ? cs.newDrawable(act.getResources()) : cover);
            iv.setScaleType(ImageView.ScaleType.CENTER_CROP);
            iv.setOutlineProvider(new ViewOutlineProvider() {
                @Override public void getOutline(View v, Outline o) { o.setRoundRect(0, 0, v.getWidth(), v.getHeight(), 18f * dp); }
            });
            iv.setClipToOutline(true);
            iv.setElevation(6 * dp);
            iv.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            return iv;
        }
        TextView t = Ui.tile(act, g.name, sizeDp);
        t.setBackground(Switch2Home.round(0xFF2896E8, 18f * dp, 0, 0));
        t.setTextColor(Color.WHITE);
        return t;
    }

    /** The status pill: a coloured dot and the launcher's status line */
    private static View pill(MainActivity act, Switch2Home.Pal P, CharSequence text, int dot, float dp) {
        LinearLayout p = new LinearLayout(act);
        p.setOrientation(LinearLayout.HORIZONTAL);
        p.setGravity(Gravity.CENTER_VERTICAL);
        p.setBackground(Switch2Home.round(P.pill, 999f * dp, P.hair, Math.max(1, Math.round(dp))));
        p.setPadding(Math.round(8 * dp), Math.round(3 * dp), Math.round(10 * dp), Math.round(3 * dp));
        View d = new View(act);
        d.setBackground(Switch2Home.round(dot, 999f * dp, 0, 0));
        int ds = Math.round(7 * dp);
        p.addView(d, new LinearLayout.LayoutParams(ds, ds));
        TextView t = new TextView(act);
        t.setText(text.toString().replaceFirst("^[\\s•·]+", ""));   // the launcher's status starts with its own bullet: the coloured dot stands for it
        t.setTextColor(P.ink2);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        t.setTypeface(Typeface.create(Typeface.SANS_SERIF, 600, false));
        t.setMaxLines(1);
        t.setEllipsize(TextUtils.TruncateAt.END);
        LinearLayout.LayoutParams tl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        tl.leftMargin = Math.round(6 * dp);
        p.addView(t, tl);
        return p;
    }

    /** One action: an icon and a label; the primary one (Play) is the red pill. Focus: the ring colour of Home's tiles, and a small grow */
    private static View row(MainActivity act, Switch2Home.Pal P, int icon, String label, boolean primary, boolean enabled, float dp, Runnable onClick) {
        LinearLayout r = new LinearLayout(act);
        r.setOrientation(LinearLayout.HORIZONTAL);
        r.setGravity(Gravity.CENTER_VERTICAL);
        int ph = Math.round((primary ? 20 : 14) * dp);
        r.setPadding(ph, 0, ph, 0);
        r.setFocusable(enabled);
        r.setClickable(enabled);
        r.setDefaultFocusHighlightEnabled(false);
        r.setEnabled(enabled);
        r.setAlpha(enabled ? 1f : 0.45f);
        int fill = primary ? Switch2Home.NINTENDO_RED : P.row;
        int ink = primary ? Color.WHITE : P.ink;
        r.setBackground(rowBg(P, fill, primary, dp));
        r.setContentDescription(label);
        if (enabled) r.setOnClickListener(v -> onClick.run());
        r.setOnFocusChangeListener((v, has) ->
                v.animate().scaleX(has ? 1.025f : 1f).scaleY(has ? 1.025f : 1f).setStartDelay(0).setDuration(160).setInterpolator(new OvershootInterpolator(2f)).start());

        ImageView ic = new ImageView(act);
        ic.setImageDrawable(Switch2Icons.of(icon, ink));
        ic.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        int is = Math.round((primary ? 18 : 20) * dp);
        r.addView(ic, new LinearLayout.LayoutParams(is, is));

        TextView t = new TextView(act);
        t.setText(label);
        t.setTextColor(ink);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, primary ? 17 : 14.5f);
        t.setTypeface(Typeface.create(Typeface.SANS_SERIF, primary ? 750 : 620, false));
        t.setMaxLines(1);
        t.setEllipsize(TextUtils.TruncateAt.END);
        LinearLayout.LayoutParams tl = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        tl.leftMargin = Math.round((primary ? 12 : 10) * dp);
        r.addView(t, tl);
        return r;
    }

    private static Drawable rowBg(Switch2Home.Pal P, int fill, boolean primary, float dp) {
        float rad = (primary ? 16f : 14f) * dp;
        int ring = Math.max(2, Math.round(3f * dp));
        StateListDrawable sd = new StateListDrawable();
        sd.addState(new int[] {android.R.attr.state_focused}, Switch2Home.round(fill, rad, P.ring1, ring));
        GradientDrawable norm = Switch2Home.round(fill, rad, primary ? 0 : P.hair, primary ? 0 : Math.max(1, Math.round(dp)));
        sd.addState(new int[] {}, new RippleDrawable(ColorStateList.valueOf(primary ? 0x33FFFFFF : 0x2200C2FF), norm, Switch2Home.round(Color.BLACK, rad, 0, 0)));
        return sd;
    }
}
