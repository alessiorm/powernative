package dev.nxnative.android;

import android.content.Context;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.File;

/**
 * What shows between Play and the game's first picture (GameActivity): the game's cover and name, a bar and one line. The same screen says that the game loads and, while the
 * host holds the game to make its pipelines (PrepareScreen), how far that is, with Skip: the player sees one screen that changes its words, not two. It is always dark, as
 * the game's window is
 */
final class StartScreen extends FrameLayout {
    private final TextView line, count, note, skip;
    private final ProgressBar bar;

    StartScreen(Context c, String name, Game game, Runnable onSkip) {
        super(c);
        setBackgroundColor(0xFF121113);
        LinearLayout row = new LinearLayout(c);
        row.setGravity(Gravity.CENTER_VERTICAL);
        TextView tile = Ui.tile(c, name, 148);
        row.addView(tile);
        if (game != null && !Covers.show(tile, game)) GameMeta.load(c, game, m -> { if (m.icon != null) Ui.tileIcon(tile, m.icon); });
        LinearLayout col = new LinearLayout(c);
        col.setOrientation(LinearLayout.VERTICAL);
        TextView title = words(c, name, 22, 0xFFFFFFFF, true);
        title.setMaxLines(2);
        title.setEllipsize(android.text.TextUtils.TruncateAt.END);
        col.addView(title);
        line = words(c, Tx.s(R.string.start_loading), 15, 0xFFE8E4DC, false);
        line.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        Ui.add(col, line, 4);
        bar = Ui.progress(c);
        bar.setMax(1000);
        bar.setIndeterminate(true);
        bar.setIndeterminateTintList(android.content.res.ColorStateList.valueOf(0xFFF9D65C));
        bar.setProgressTintList(android.content.res.ColorStateList.valueOf(0xFFF9D65C));
        bar.setProgressBackgroundTintList(android.content.res.ColorStateList.valueOf(0x33FFFFFF));
        Ui.add(col, bar, 12, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Ui.dp(c, 8)));
        count = words(c, "", 13, 0xB3FFFFFF, false);
        Ui.add(col, count, 8);
        note = words(c, Tx.s(R.string.start_loading_note), 13, 0x99FFFFFF, false);
        Ui.add(col, note, 2);
        skip = skipButton(c, 0x26FFFFFF, onSkip);
        skip.setVisibility(GONE);
        Ui.add(col, skip, 14, Ui.wrap());
        count.setVisibility(GONE);
        boolean narrow = c.getResources().getConfiguration().screenWidthDp < 600;
        if (narrow) row.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(Ui.dp(c, narrow ? 280 : 360), ViewGroup.LayoutParams.WRAP_CONTENT);
        if (narrow) lp.topMargin = Ui.dp(c, 20); else lp.setMarginStart(Ui.dp(c, 28));
        row.addView(col, lp);
        addView(row, new LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
    }

    static TextView skipButton(Context c, int background, Runnable onSkip) {
        TextView skip = words(c, Tx.s(R.string.start_skip), 14, 0xFFFFFFFF, true);
        skip.setPadding(Ui.dp(c, 22), Ui.dp(c, 11), Ui.dp(c, 22), Ui.dp(c, 11));
        skip.setBackground(Ui.ripple(c, Ui.round(background, Ui.dp(c, 14), 0, 0)));
        skip.setClickable(true);
        skip.setFocusable(true);
        skip.setOnClickListener(v -> onSkip.run());
        skip.setMinHeight(Ui.dp(c, 48));
        skip.setGravity(Gravity.CENTER);
        return skip;
    }

    private static TextView words(Context c, CharSequence s, int sp, int color, boolean bold) {
        TextView t = new TextView(c);
        t.setText(s);
        t.setTextSize(sp);
        t.setTextColor(color);
        if (bold) t.setTypeface(android.graphics.Typeface.DEFAULT_BOLD);
        return t;
    }

    /** The host's hold (PrepareScreen.parse): the shaders' share, the time left, the count, and Skip. It takes the touches the held game would get */
    void shaders(int[] st) {
        if (skip.getVisibility() != VISIBLE) {
            line.setText(Tx.s(R.string.start_shaders));
            note.setText(Tx.s(R.string.start_shaders_note));
            count.setVisibility(VISIBLE);
            skip.setVisibility(VISIBLE);
            setClickable(true);
            if (!isInTouchMode()) skip.requestFocus();
        }
        bar.setIndeterminate(false);
        bar.setProgress(Math.round(PrepareScreen.fraction(st) * 1000));
        count.setText(PrepareScreen.left(st) + "  \u00b7  " + PrepareScreen.count(st));
    }

    /** Back to loading: the hold is over, the game goes on to its first picture */
    void loading() {
        if (skip.getVisibility() != VISIBLE) return;
        line.setText(Tx.s(R.string.start_loading));
        note.setText(Tx.s(R.string.start_loading_note));
        count.setVisibility(GONE);
        skip.setVisibility(GONE);
        setClickable(false);
        bar.setIndeterminate(true);
    }

    /** The game named by a start's intent (MainActivity.launchGame), null when it carries no folders */
    static Game gameOf(android.content.Intent i) {
        String g = i.getStringExtra("game"), p = i.getStringExtra("pack");
        return g == null || p == null || !new File(g).exists() ? null : new Game(String.valueOf(i.getStringExtra("title_id")), String.valueOf(i.getStringExtra("name")), g, p);
    }
}
