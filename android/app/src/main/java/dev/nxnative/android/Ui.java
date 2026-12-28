package dev.nxnative.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;

/**
 * The launcher's building blocks, in code like the rest of the launcher (no layouts, no AndroidX), in the banana palette (res/values/colors.xml, values-night for dark
 * mode; themes.xml's Theme.Banana). One small design system so every screen looks the same:
 * <ul>
 * <li>Type: page title 24 sp heavy, heading 18 sp bold, body 15 sp, small 13 sp, section label 12 sp caps; buttons 15 sp semibold, one line.</li>
 * <li>Shapes: cards 20 dp corners with a hairline edge; buttons and icon buttons 14 dp corners (a card's big action 16 dp).</li>
 * <li>Spacing: every page has the same gutter (20 dp, 16 dp on a narrow screen), the same header (Ui.header: 56 dp, 8 dp under the status bar); cards 18 dp inside,
 * 12 dp between cards, 24 dp before a section label.</li>
 * <li>Button and header icons are vector drawables (res/drawable/ic_*.xml) tinted from the palette, so they look the same on every phone; list rows keep their
 * emoji tiles.</li>
 * </ul>
 */
final class Ui {
    private Ui() {}

    enum Kind { PRIMARY, TONAL, SOFT, DANGER, QUIET }   // SOFT: a subtle fill for use on a tinted surface

    static final int GAP = 12, SECTION_GAP = 24;

    static int dp(Context c, float v) { return Math.round(v * c.getResources().getDisplayMetrics().density); }
    static int col(Context c, int res) { return c.getColor(res); }

    static GradientDrawable round(int fill, float radiusPx, int stroke, int strokePx) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(radiusPx);
        if (strokePx > 0) g.setStroke(strokePx, stroke);
        return g;
    }

    /** A touch ripple in peel brown over a shape (the shape is its mask) */
    static Drawable ripple(Context c, GradientDrawable shape) {
        GradientDrawable mask = new GradientDrawable();   // an opaque copy of the shape: a transparent button (QUIET) still shows its ripple
        mask.setColor(Color.BLACK);
        mask.setCornerRadius(shape.getCornerRadius());
        return new RippleDrawable(ColorStateList.valueOf(0x336B4423), shape, mask);
    }

    static Typeface face(int weight) { return Typeface.create(Typeface.SANS_SERIF, weight, false); }

    /** A vector icon (res/drawable/ic_*.xml) tinted with a palette color */
    static Drawable icon(Context c, int drawable, int colorRes) {
        Drawable d = c.getDrawable(drawable).mutate();
        d.setTint(col(c, colorRes));
        return d;
    }

    // ---- Text ----

    static TextView text(Context c, CharSequence s, float sp, int colorRes, int weight) {
        TextView t = new TextView(c);
        t.setText(s);
        t.setTextSize(sp);
        t.setTextColor(col(c, colorRes));
        t.setTypeface(face(weight));
        t.setLineSpacing(0, 1.1f);
        return t;
    }

    /** Android text selection makes a label a controller target. Keep touch copying without taking input focus. */
    static void copyOnHold(TextView text) {
        text.setFocusable(false);
        text.setOnLongClickListener(v -> {
            android.content.ClipboardManager clipboard = v.getContext().getSystemService(android.content.ClipboardManager.class);
            if (clipboard == null) return false;
            clipboard.setPrimaryClip(android.content.ClipData.newPlainText("Banana Native", text.getText().toString()));
            return true;
        });
    }

    static TextView title(Context c, CharSequence s) {
        TextView t = text(c, s, 24, R.color.bn_text, 800);
        t.setLetterSpacing(-0.01f);
        t.setMaxLines(2);   // a long title wraps (two lines) rather than ends in an ellipsis
        t.setEllipsize(TextUtils.TruncateAt.END);
        return t;
    }
    static TextView heading(Context c, CharSequence s) { return text(c, s, 18, R.color.bn_text, 700); }
    static TextView body(Context c, CharSequence s) { return text(c, s, 15, R.color.bn_text, 400); }
    static TextView small(Context c, CharSequence s) { return text(c, s, 13, R.color.bn_text_2, 400); }

    /** A rounded little label (the build tag, a step) */
    static TextView chip(Context c, CharSequence s) {
        TextView t = text(c, s, 12, R.color.bn_text_2, 600);
        t.setBackground(round(col(c, R.color.bn_tint), dp(c, 999), 0, 0));
        t.setPadding(dp(c, 10), dp(c, 5), dp(c, 10), dp(c, 5));
        return t;
    }

    /** A group's label above its card (the settings page, a sheet) */
    static TextView section(Context c, CharSequence s) {
        TextView t = text(c, s, 12, R.color.bn_text_2, 700);
        t.setAllCaps(true);
        t.setLetterSpacing(0.08f);
        t.setPadding(dp(c, 4), 0, 0, 0);
        t.setAccessibilityHeading(true);
        t.setTag("section");   // the wide Settings page splits its column at these (MainActivity.buildSettings)
        return t;
    }

    /** A short state: a colored dot and a word (Ready, Shaders needed, …) */
    static TextView status(Context c, CharSequence s, int colorRes) {
        TextView t = text(c, "", 13, colorRes, 600);
        status(t, s, colorRes);
        return t;
    }

    static void status(TextView t, CharSequence s, int colorRes) {
        t.setText("●  " + s);
        t.setContentDescription(s);   // the dot is decoration: a screen reader says the state only
        t.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);   // the state changes while the screen shows (Checking… → Ready): said when it does
        t.setTextColor(col(t.getContext(), colorRes));
    }

    /**
     * Details, closed by default: a "Details" text button that opens the technical part of a message (file paths, a tool's last error line, build IDs, the logs'
     * folder) as read-only text with Copy, so the main text stays short and plain and the rest can still be read, copied and sent with a report. set("") hides it all
     */
    static final class Details extends LinearLayout {
        final Button toggle;
        final TextView text;
        final Button copy;

        Details(Context c) {
            super(c);
            setOrientation(VERTICAL);
            toggle = button(c, Tx.s(R.string.game_details), Kind.QUIET, v -> open(!isOpen()));
            flat(toggle);
            addView(toggle, wrap());
            text = small(c, "");
            text.setVisibility(GONE);
            addView(text, fill());
            copy = button(c, Tx.s(R.string.common_copy_details), Kind.QUIET, v -> {
                android.content.ClipboardManager cm = c.getSystemService(android.content.ClipboardManager.class);
                if (cm != null) cm.setPrimaryClip(android.content.ClipData.newPlainText("Banana Native details", text.getText()));
                android.widget.Toast.makeText(c, Tx.s(R.string.common_details_copied), android.widget.Toast.LENGTH_SHORT).show();
            });
            flat(copy);
            copy.setVisibility(GONE);
            addView(copy, wrap());
            open(false);
        }

        /** A text button whose words start at the column's own edge, under the text above it */
        private static void flat(Button b) {
            b.setPadding(0, 0, dp(b.getContext(), 12), 0);
            b.setMinWidth(0);
            b.setMinimumWidth(0);
            b.setGravity(Gravity.CENTER_VERTICAL | Gravity.START);
        }

        boolean isOpen() { return text.getVisibility() == VISIBLE; }

        void open(boolean on) {
            text.setVisibility(on ? VISIBLE : GONE);
            copy.setVisibility(on ? VISIBLE : GONE);
            toggle.setText(on ? Tx.s(R.string.common_hide_details) : Tx.s(R.string.common_details));
            toggle.setContentDescription(on ? Tx.s(R.string.common_hide_details) : Tx.s(R.string.common_show_details));
        }

        /** The details to show (the view hides when there are none); an open view stays open */
        Details set(CharSequence s) {
            boolean none = s == null || s.length() == 0;
            if (!none && !s.toString().contentEquals(text.getText())) text.setText(s);
            setVisibility(none ? GONE : VISIBLE);
            return this;
        }
    }

    static Details details(Context c, CharSequence s) { return new Details(c).set(s); }

    /**
     * A message with its details apart: the plain text (what happened, what to do) and Details below it (closed). The caller adds the buttons; with none it gets OK
     */
    static AlertDialog.Builder explain(Activity a, CharSequence title, CharSequence message, CharSequence detail) {
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(body(a, message));
        if (detail != null && detail.length() > 0) add(box, details(a, detail), 8);
        return sheet(a, title, box);
    }

    /** A small warning chip ("! Pack from other tools") whose tap shows the whole sentence in a small dialog */
    static TextView warnChip(Activity a, CharSequence s, CharSequence title, CharSequence message) {
        TextView t = text(a, "!  " + s, 12, R.color.bn_text, 600);
        t.setBackground(ripple(a, round(col(a, R.color.bn_warn_tint), dp(a, 999), 0, 0)));
        t.setPadding(dp(a, 10), dp(a, 5), dp(a, 12), dp(a, 5));
        t.setSingleLine(true);
        t.setEllipsize(TextUtils.TruncateAt.END);
        t.setContentDescription(Tx.s(R.string.common_tap_for_details, s));
        t.setOnClickListener(v -> new PadFocus.Builder(a).setTitle(title).setMessage(message).setPositiveButton(android.R.string.ok, null).show());
        return t;
    }

    /** A game's tile: the first letter of its name on banana yellow, rounded */
    static TextView tile(Context c, String name, int sizeDp) {
        String n = name == null ? "" : name.trim();
        TextView t = text(c, n.isEmpty() ? "?" : n.substring(0, n.offsetByCodePoints(0, 1)).toUpperCase(java.util.Locale.ROOT), sizeDp * 0.4f, R.color.bn_on_banana, 800);
        t.setGravity(Gravity.CENTER);
        t.setIncludeFontPadding(false);
        t.setBackground(round(col(c, R.color.bn_banana), dp(c, Math.min(22, sizeDp * 0.24f)), 0, 0));
        t.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        t.setLayoutParams(new LinearLayout.LayoutParams(dp(c, sizeDp), dp(c, sizeDp)));
        return t;
    }

    /** The picture cut to the box of its visible pixels, drawn in on the sides by a hair so no clear corner is left */
    private static android.graphics.Bitmap visibleBox(android.graphics.Bitmap b) {
        final int N = 64;
        android.graphics.Bitmap sm = android.graphics.Bitmap.createScaledBitmap(b, N, N, true);
        int x0 = N, y0 = N, x1 = -1, y1 = -1;
        for (int y = 0; y < N; y++) for (int x = 0; x < N; x++)
            if (android.graphics.Color.alpha(sm.getPixel(x, y)) > 200) { x0 = Math.min(x0, x); x1 = Math.max(x1, x); y0 = Math.min(y0, y); y1 = Math.max(y1, y); }
        if (x1 < 0 || (x0 == 0 && y0 == 0 && x1 == N - 1 && y1 == N - 1)) return b;
        int w = b.getWidth(), h = b.getHeight();
        int l = x0 * w / N, t = y0 * h / N, r = (x1 + 1) * w / N, bt = (y1 + 1) * h / N;
        int inx = Math.max(1, (r - l) / 24), iny = Math.max(1, (bt - t) / 24);
        l += inx; r -= inx; t += iny; bt -= iny;
        return r - l < 8 || bt - t < 8 ? b : android.graphics.Bitmap.createBitmap(b, l, t, r - l, bt - t);
    }

    /** The average colour of a picture's visible pixels (opaque result) */
    private static int iconBase(android.graphics.Bitmap b) {
        android.graphics.Bitmap sm = android.graphics.Bitmap.createScaledBitmap(b, 16, 16, true);
        long r = 0, g = 0, bl = 0, n = 0;
        for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
            int p = sm.getPixel(x, y);
            if (android.graphics.Color.alpha(p) < 200) continue;
            r += android.graphics.Color.red(p); g += android.graphics.Color.green(p); bl += android.graphics.Color.blue(p); n++;
        }
        return n == 0 ? 0xFF2A2A2E : android.graphics.Color.rgb((int) (r / n), (int) (g / n), (int) (bl / n));
    }

    /** Shows a picture (the game's icon) in a tile made by tile(), in place of its letter and with the same rounded corners. Pass null to get the letter back */
    static void tileIcon(TextView t, android.graphics.Bitmap b) {
        Context c = t.getContext();
        if (b == null) { t.setTextColor(col(c, R.color.bn_on_banana)); t.setBackground(round(col(c, R.color.bn_banana), dp(c, 22), 0, 0)); return; }
        if (b.hasAlpha()) b = visibleBox(b);   // a picture with a clear margin (rounded corners, an inset) is cut to what it shows, so it fills the tile
        android.graphics.drawable.Drawable d = new android.graphics.drawable.BitmapDrawable(c.getResources(), b);
        if (b.hasAlpha()) d = new android.graphics.drawable.LayerDrawable(new android.graphics.drawable.Drawable[]{new android.graphics.drawable.ColorDrawable(iconBase(b)), d});   // a picture with clear parts sits on its own colour, not on the page
        t.setBackground(d);
        t.setTextColor(android.graphics.Color.TRANSPARENT);   // only hidden, so the letter is still there if the tile is reused for another game
        t.setOutlineProvider(new android.view.ViewOutlineProvider() {
            @Override public void getOutline(View v, android.graphics.Outline o) { o.setRoundRect(0, 0, v.getWidth(), v.getHeight(), Math.min(dp(c, 22), v.getWidth() * 0.24f)); }   // a small cover gets smaller corners
        });
        t.setClipToOutline(true);
    }

    // ---- Containers ----

    /** A card: rounded, a hairline peel edge, vertical, 18 dp inside */
    static LinearLayout card(Context c) {
        LinearLayout l = new LinearLayout(c);
        l.setOrientation(LinearLayout.VERTICAL);
        l.setBackground(round(col(c, R.color.bn_card), dp(c, 24), col(c, R.color.bn_card_stroke), dp(c, 1)));
        int p = dp(c, 14);
        l.setPadding(p, p, p, p);
        return l;
    }

    /** A card for list rows (settings, the Readiness check): the rows reach close to its edges */
    static LinearLayout listCard(Context c) {
        LinearLayout l = card(c);
        l.setPadding(dp(c, 4), dp(c, 3), dp(c, 4), dp(c, 3));
        return l;
    }

    /** A card inside a card: the tint color, no edge */
    static LinearLayout inner(Context c, int fillRes) {
        LinearLayout l = new LinearLayout(c);
        l.setOrientation(LinearLayout.VERTICAL);
        l.setBackground(round(col(c, fillRes), dp(c, 18), 0, 0));
        int p = dp(c, 14);
        l.setPadding(p, p, p, p);
        return l;
    }

    static LinearLayout row(Context c) {
        LinearLayout r = new LinearLayout(c);
        r.setOrientation(LinearLayout.HORIZONTAL);
        r.setGravity(Gravity.CENTER_VERTICAL);
        return r;
    }

    static LinearLayout.LayoutParams fill() { return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT); }
    static LinearLayout.LayoutParams wrap() { return new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT); }
    static LinearLayout.LayoutParams weight() { return new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1); }

    /** Adds v to a vertical parent with a gap above it (none for the first child) */
    static <V extends View> V add(LinearLayout parent, V v, int gapDp) { return add(parent, v, gapDp, fill()); }
    static <V extends View> V add(LinearLayout parent, V v, int gapDp, LinearLayout.LayoutParams lp) {
        if (parent.getChildCount() > 0) lp.topMargin = dp(parent.getContext(), gapDp);
        parent.addView(v, lp);
        return v;
    }

    static View spacer(Context c) { View v = new View(c); v.setLayoutParams(new LinearLayout.LayoutParams(0, 1, 1)); return v; }

    /** A thin line between a sheet's groups */
    static View divider(Context c) {
        View v = new View(c);
        v.setBackgroundColor(col(c, R.color.bn_card_stroke));
        v.setLayoutParams(new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(c, 1)));
        return v;
    }

    /** The header of rows that fold away: its label, "Show 12" or "Hide", and a chevron. The whole line is the touch target */
    static final class Fold {
        final LinearLayout head;
        final TextView act;
        private final String label;
        private final ImageView chevron;

        Fold(Context c, String label, View.OnClickListener l) {
            this.label = label;
            head = row(c);
            head.setMinimumHeight(dp(c, 44));
            head.setBackground(ripple(c, round(Color.TRANSPARENT, dp(c, 12), 0, 0)));
            head.addView(section(c, label), weight());
            act = text(c, "", 13, R.color.bn_accent, 700);
            act.setPadding(dp(c, 8), 0, dp(c, 4), 0);
            head.addView(act);
            chevron = new ImageView(c);
            chevron.setImageDrawable(icon(c, R.drawable.ic_chevron, R.color.bn_accent));
            chevron.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            head.addView(chevron, new LinearLayout.LayoutParams(dp(c, 20), dp(c, 20)));
            head.setClickable(true);
            head.setFocusable(true);
            head.setOnClickListener(l);
        }

        /** What the header says for its count rows */
        void show(boolean open, int count) {
            act.setText(open ? Tx.s(R.string.common_hide) : Tx.s(R.string.game_show_n, count));
            chevron.setRotation(open ? -90 : 90);
            head.setContentDescription(label + ": " + act.getText());
        }
    }

    // ---- Pages ----

    /**
     * A page's scrolling column, added to a frame: the same gutter and top spacing on every screen, clear of the status bar, the navigation bar and a cutout (edge
     * to edge, targetSdk 35), at a readable width centered on a wide window, with a cream scrim under the status bar so scrolled cards never run under the clock.
     * Returns the column to fill.
     */
    static LinearLayout page(Activity a, FrameLayout frame, int maxWidthDp) { return page(a, frame, maxWidthDp, false); }

    /** The same; with a bar below the page (ReleasePage's Update / Later), which takes the navigation bar's inset itself: the page keeps a plain 16 dp under its last row */
    static LinearLayout page(Activity a, FrameLayout frame, int maxWidthDp, boolean barBelow) { return page(a, frame, maxWidthDp, barBelow, false); }

    /** A page that never scrolls up or down (Home: its games scroll sideways in their own row): the frame takes no vertical drag and does not move */
    private static final class FixedScroll extends ScrollView {
        FixedScroll(Context c) { super(c); }
        @Override public boolean onInterceptTouchEvent(android.view.MotionEvent e) { return false; }
        @Override public boolean onTouchEvent(android.view.MotionEvent e) { return false; }
        @Override public void scrollTo(int x, int y) { }
        /** The column is exactly as high as the window leaves: a split page's right pane then has a bound and scrolls itself, instead of growing as tall as its rows */
        @Override protected void measureChildWithMargins(View child, int widthSpec, int widthUsed, int heightSpec, int heightUsed) {
            ViewGroup.MarginLayoutParams lp = (ViewGroup.MarginLayoutParams) child.getLayoutParams();
            int w = getChildMeasureSpec(widthSpec, getPaddingLeft() + getPaddingRight() + lp.leftMargin + lp.rightMargin + widthUsed, lp.width);
            int h = Math.max(0, MeasureSpec.getSize(heightSpec) - getPaddingTop() - getPaddingBottom() - lp.topMargin - lp.bottomMargin);
            child.measure(w, MeasureSpec.makeMeasureSpec(h, MeasureSpec.EXACTLY));
        }
        @Override public boolean requestChildRectangleOnScreen(View child, android.graphics.Rect r, boolean immediate) { return false; }
    }

    static LinearLayout page(Activity a, FrameLayout frame, int maxWidthDp, boolean barBelow, boolean fixed) {
        // Edge to edge on every Android: from Android 15 targetSdk 35 makes it so, but before it the window keeps its content clear of the bars itself and
        // consumes the insets, so the listener below never ran and the column had no gutter and no width limit (cards from edge to edge on Android 13)
        a.getWindow().setDecorFitsSystemWindows(false);
        View scrim = new View(a);
        scrim.setBackgroundColor((col(a, R.color.bn_bg) & 0x00FFFFFF) | 0xEE000000);
        ScrollView scroll = fixed ? new FixedScroll(a) : new ScrollView(a);
        scroll.setFocusable(false);
        scroll.setFillViewport(true);
        if (fixed) scroll.setVerticalScrollBarEnabled(false);
        scroll.setClipToPadding(false);
        scroll.setScrollBarStyle(View.SCROLLBARS_OUTSIDE_OVERLAY);
        LinearLayout content = new LinearLayout(a);
        content.setOrientation(LinearLayout.VERTICAL);
        scroll.addView(content, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        frame.addView(scroll, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        frame.addView(scrim, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0));
        scroll.setOnApplyWindowInsetsListener((v, in) -> {
            Insets i = in.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            int w = a.getResources().getDisplayMetrics().widthPixels;
            int gutter = dp(a, a.getResources().getConfiguration().screenWidthDp < 360 ? 16 : 20);
            int side = Math.max(gutter, (w - i.left - i.right - dp(a, maxWidthDp)) / 2);
            v.setPadding(side + i.left, i.top + dp(a, 8), side + i.right, barBelow ? dp(a, 16) : i.bottom + dp(a, fixed ? 2 : 24));   // the fixed pages end right above the navigation bar
            scrim.getLayoutParams().height = i.top;
            scrim.requestLayout();
            return in;
        });
        frame.requestApplyInsets();   // a page built after the first layout gets the insets again (else it starts under the status bar)
        return content;
    }

    /** A page's header, the same on every screen: 56 dp high; a leading view (the banana badge, or a back button), the title, and an optional trailing button */
    static LinearLayout header(Context c, View leading, CharSequence title, View trailing) { return header(c, leading, title, null, trailing); }

    /** The same, with a small line under the title in the accent yellow (Home: the build identifier, Prefs.buildId), or none when null */
    static LinearLayout header(Context c, View leading, CharSequence title, CharSequence subtitle, View trailing) {
        LinearLayout h = row(c);
        h.setMinimumHeight(dp(c, 56));
        if (leading != null) h.addView(leading);
        TextView t = title(c, title);
        t.setAccessibilityHeading(true);
        int pad = dp(c, leading != null ? 14 : 4);
        if (subtitle == null) {
            t.setPadding(pad, 0, dp(c, 8), 0);
            h.addView(t, weight());
        } else {
            LinearLayout col = new LinearLayout(c);
            col.setOrientation(LinearLayout.VERTICAL);
            col.setPadding(pad, 0, dp(c, 8), 0);
            col.addView(t);
            TextView s = text(c, subtitle, 11, R.color.bn_accent, 600);
            s.setMaxLines(3);   // the build tag and its commit wrap rather than end in an ellipsis
            s.setEllipsize(TextUtils.TruncateAt.END);
            copyOnHold(s);
            col.addView(s);
            h.addView(col, weight());
        }
        if (trailing != null) h.addView(trailing);
        return h;
    }

    /** The back button of a page's header */
    static ImageView back(Context c, View.OnClickListener l) { return iconButton(c, R.drawable.ic_back, Tx.s(R.string.common_back), Kind.TONAL, l); }

    /**
     * Makes a card one touch target that a D-pad or controller can reach: focusable, with an accent ring while focused (the ring replaces the edge, so nothing moves),
     * and l on a tap or the controller's confirm button. The card's own buttons stay separate stops
     */
    static void focusCard(Context c, LinearLayout card, View.OnClickListener l) {
        android.graphics.drawable.StateListDrawable s = new android.graphics.drawable.StateListDrawable();
        s.addState(new int[]{android.R.attr.state_focused}, round(col(c, R.color.bn_card), dp(c, 24), col(c, R.color.bn_banana_deep), dp(c, 3.5f)));
        s.addState(new int[]{}, card.getBackground());
        card.setBackground(s);
        card.setFocusable(true);
        card.setClickable(true);
        card.setOnClickListener(l);
    }

    /** A state line as a pill (the tint, a hairline edge), like the state chip of the settings pages; the words and their color are set by status() */
    static TextView pill(TextView t) {
        Context c = t.getContext();
        t.setBackground(round(col(c, R.color.bn_tint), dp(c, 999), col(c, R.color.bn_card_stroke), dp(c, 1)));
        t.setPadding(dp(c, 10), dp(c, 4), dp(c, 12), dp(c, 4));
        return t;
    }

    /** A group's label with an action at its right ("Your games" and Add game) */
    static LinearLayout sectionHeader(Context c, CharSequence label, View action) {
        LinearLayout top = row(c);
        top.addView(section(c, label), weight());
        top.addView(action);
        return top;
    }

    // ---- Buttons ----

    private static void style(Context c, View b, Kind k, float radiusDp) {
        int fill;
        switch (k) {
            case PRIMARY: fill = col(c, R.color.bn_banana); break;
            case TONAL: fill = col(c, R.color.bn_tint); break;
            case SOFT: fill = (col(c, R.color.bn_text) & 0x00FFFFFF) | 0x14000000; break;
            case DANGER: fill = col(c, R.color.bn_danger_tint); break;
            default: fill = Color.TRANSPARENT; break;
        }
        b.setBackground(ripple(c, round(fill, dp(c, radiusDp), 0, 0)));
        PadFocus.action(b);
    }

    private static int textColor(Kind k) {
        switch (k) {
            case PRIMARY: return R.color.bn_on_banana;
            case DANGER: return R.color.bn_danger;
            case QUIET: return R.color.bn_accent;
            default: return R.color.bn_text;
        }
    }

    /**
     * A button: 48 dp high, 14 dp corners, one line (labels are kept short; the button grows to fit its label, and a half-width one ellipsizes rather than wraps).
     * PRIMARY banana yellow, TONAL the soft tint, SOFT a subtle fill, DANGER red-orange on its tint, QUIET text only in the accent. Disabled ones fade
     */
    static Button button(Context c, CharSequence s, Kind k, View.OnClickListener l) {
        Button b = new Button(c) {
            @Override public void setEnabled(boolean on) { super.setEnabled(on); setAlpha(on ? 1f : 0.42f); }
        };
        b.setText(s);
        b.setAllCaps(false);
        b.setTextSize(15);
        b.setTypeface(face(k == Kind.PRIMARY ? 700 : 600));
        b.setLetterSpacing(0f);
        b.setStateListAnimator(null);
        b.setMinWidth(dp(c, 64));
        b.setMinimumWidth(dp(c, 64));
        b.setMinHeight(dp(c, 48));
        b.setMinimumHeight(dp(c, 48));
        int h = dp(c, k == Kind.QUIET ? 12 : 18);
        b.setPadding(h, 0, h, 0);
        b.setSingleLine(true);
        b.setEllipsize(TextUtils.TruncateAt.END);
        b.setGravity(Gravity.CENTER);
        b.setIncludeFontPadding(false);
        b.setTextColor(col(c, textColor(k)));
        style(c, b, k, 14);
        b.setOnClickListener(l);
        return b;
    }

    /** A card's big action (Play, Prepare, Add game): an icon and a label centered, 56 dp high; setText changes the label, setIcon the icon */
    static final class Action extends LinearLayout {
        final ImageView icon;
        final TextView label;
        final Kind kind;

        Action(Context c, int drawable, CharSequence s, Kind k, View.OnClickListener l) {
            super(c);
            kind = k;
            setOrientation(HORIZONTAL);
            setGravity(Gravity.CENTER);
            setMinimumHeight(dp(c, 56));
            setPadding(dp(c, 20), 0, dp(c, 20), 0);
            style(c, this, k, 16);
            setClickable(true);
            setFocusable(true);
            icon = new ImageView(c);
            icon.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
            addView(icon, new LinearLayout.LayoutParams(dp(c, 22), dp(c, 22)));
            label = text(c, s, 17, textColor(k), 700);
            label.setSingleLine(true);
            label.setIncludeFontPadding(false);
            LinearLayout.LayoutParams lp = wrap();
            lp.setMarginStart(dp(c, 10));
            addView(label, lp);
            setIcon(drawable);
            setContentDescription(s);
            setOnClickListener(l);
        }

        void setText(CharSequence s) { label.setText(s); setContentDescription(s); }

        void setIcon(int drawable) {
            icon.setImageDrawable(drawable == 0 ? null : Ui.icon(getContext(), drawable, textColor(kind)));
            icon.setVisibility(drawable == 0 ? GONE : VISIBLE);
        }

        @Override public void setEnabled(boolean on) { super.setEnabled(on); setAlpha(on ? 1f : 0.42f); }
        @Override public CharSequence getAccessibilityClassName() { return Button.class.getName(); }
    }

    static Action action(Context c, int drawable, CharSequence s, Kind k, View.OnClickListener l) { return new Action(c, drawable, s, k, l); }

    /** A square icon button, 44 dp, 14 dp corners (a page's back and settings buttons, a card's ⋯) */
    static ImageView iconButton(Context c, int drawable, String description, Kind k, View.OnClickListener l) {
        ImageView v = new ImageView(c);
        v.setImageDrawable(icon(c, drawable, R.color.bn_text));
        v.setScaleType(ImageView.ScaleType.CENTER);
        style(c, v, k, 14);
        v.setContentDescription(description);
        v.setClickable(true);
        v.setFocusable(true);
        v.setOnClickListener(l);
        v.setLayoutParams(new LinearLayout.LayoutParams(dp(c, 44), dp(c, 44)));
        return v;
    }

    /** Two buttons side by side, each half the width */
    static LinearLayout pair(Context c, View a, View b) {
        LinearLayout r = row(c);
        r.addView(a, weight());
        if (b != null) {
            LinearLayout.LayoutParams lp = weight();
            lp.setMarginStart(dp(c, 10));
            r.addView(b, lp);
        }
        return r;
    }

    /** The banana with a face in a leaf-green circle (Home's header) */
    static ImageView badge(Context c, int sizeDp) {
        ImageView v = new ImageView(c);
        v.setImageDrawable(c.getDrawable(R.drawable.ic_launcher_pn));   // PowerNative chip
        GradientDrawable g = new GradientDrawable();
        g.setShape(GradientDrawable.OVAL);
        g.setColor(0xFF141414);
        v.setBackground(g);
        v.setScaleType(ImageView.ScaleType.FIT_CENTER);
        v.setLayoutParams(new LinearLayout.LayoutParams(dp(c, sizeDp), dp(c, sizeDp)));
        v.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        return v;
    }

    static ProgressBar progress(Context c) {
        ProgressBar bar = new ProgressBar(c, null, android.R.attr.progressBarStyleHorizontal);
        bar.setProgressTintList(ColorStateList.valueOf(col(c, R.color.bn_banana_deep)));
        bar.setProgressBackgroundTintList(ColorStateList.valueOf(col(c, R.color.bn_card_stroke)));
        bar.setScaleY(1.6f);
        return bar;
    }

    // ---- List rows ----

    /**
     * One row of a list card or a sheet: an emoji tile, a one-line title over its value across the whole width (up to three lines: the value, or for a switch what its
     * state does, says(…)), a short status line when the setting needs something (status(…): "Needs Prepare again: …"), its tags on a line of their own (so they never
     * squeeze the text), a muted note, and a chevron (or a switch); the whole row is the touch target (a switch row's tap flips the switch). Compact: 52 dp high, 36 dp tiles
     */
    static final class Setting {
        final LinearLayout view;
        final TextView title, value, status, tag, badge, note;   // tag: Recommended / Changed (Ui.tag); badge: a fixed label such as Experimental; note: a muted line under them
        final TextView tile;
        private final LinearLayout tags;   // the line of the badge and the tag
        Switch toggle;

        Setting(Context c, String emoji, String title, View.OnClickListener l) {
            view = row(c);
            view.setTag(Setting.class);   // a dialog takes its side padding off (scrolled)
            view.setPadding(dp(c, 8), dp(c, 4), dp(c, 8), dp(c, 4));
            view.setMinimumHeight(dp(c, 44));
            view.setBackground(ripple(c, round(Color.TRANSPARENT, dp(c, 12), 0, 0)));
            // Android marks even a null listener clickable. Rows with an action added later become focusable then.
            if (l != null) view.setOnClickListener(l);
            tile = text(c, emoji, 15, R.color.bn_text, 400);
            tile.setGravity(Gravity.CENTER);
            tile.setIncludeFontPadding(false);
            tile.setBackground(round(col(c, R.color.bn_tint), dp(c, 11), 0, 0));
            tile.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            view.addView(tile, new LinearLayout.LayoutParams(dp(c, 32), dp(c, 32)));
            LinearLayout col = new LinearLayout(c);
            col.setOrientation(LinearLayout.VERTICAL);
            col.setPadding(dp(c, 12), 0, dp(c, 8), 0);
            this.title = text(c, title, 14, R.color.bn_text, 600);
            this.title.setMaxLines(3);   // one line at the normal font scale (titles are kept short); a large font scale wraps it rather than cut it
            this.title.setEllipsize(TextUtils.TruncateAt.END);
            col.addView(this.title);
            value = small(c, "");
            value.setTextSize(12);
            value.setMaxLines(8);   // a description wraps instead of being cut
            value.setEllipsize(TextUtils.TruncateAt.END);
            value.setVisibility(View.GONE);   // shown by value(…) when there is one
            LinearLayout.LayoutParams vp = fill();
            vp.topMargin = dp(c, 1);
            col.addView(value, vp);
            status = text(c, "", 12, R.color.bn_danger, 600);
            status.setMaxLines(2);
            status.setVisibility(View.GONE);   // shown by status(…)
            LinearLayout.LayoutParams sp = fill();
            sp.topMargin = dp(c, 2);
            col.addView(status, sp);
            tags = row(c);
            badge = Ui.tag(c, "", true);
            badge.setVisibility(View.GONE);
            LinearLayout.LayoutParams bp = wrap();
            bp.setMarginEnd(dp(c, 6));
            tags.addView(badge, bp);
            tag = Ui.tag(c, "", false);
            tag.setVisibility(View.GONE);
            tags.addView(tag, wrap());
            tags.setVisibility(View.GONE);
            LinearLayout.LayoutParams lp = wrap();
            lp.topMargin = dp(c, 3);
            col.addView(tags, lp);
            note = small(c, "");
            note.setTextSize(12);
            note.setMaxLines(8);
            note.setEllipsize(TextUtils.TruncateAt.END);
            note.setVisibility(View.GONE);   // shown by note(…)
            col.addView(note);
            view.addView(col, weight());
        }

        private void line() {
            tags.setVisibility(tag.getVisibility() == View.VISIBLE || badge.getVisibility() == View.VISIBLE ? View.VISIBLE : View.GONE);
        }

        Setting chevron(Context c) {
            ImageView ch = new ImageView(c);
            ch.setImageDrawable(icon(c, R.drawable.ic_chevron, R.color.bn_text_2));
            ch.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            view.addView(ch, new LinearLayout.LayoutParams(dp(c, 20), dp(c, 20)));
            picks = true;
            place();
            return this;
        }

        private boolean picks;   // a row that opens a choice (chevron): its value may stand at the end of the line

        /**
         * Where the value goes: a choice's short value at the end of the row, before the chevron, on a window with room for it; a longer one, or a switch's description,
         * on its own line under the title
         */
        private void place() {
            Context c = view.getContext();
            CharSequence s = value.getText();
            boolean end = picks && s.length() <= END_VALUE && s.toString().indexOf('\n') < 0 && c.getResources().getConfiguration().screenWidthDp >= 600;
            if (end == (value.getParent() == view)) return;
            ((ViewGroup) value.getParent()).removeView(value);
            value.setTextSize(end ? 14 : 12);
            value.setMaxLines(end ? 1 : 8);
            if (end) view.addView(value, 2, wrap());
            else {
                LinearLayout.LayoutParams vp = fill();
                vp.topMargin = dp(c, 1);
                ((LinearLayout) title.getParent()).addView(value, 1, vp);
            }
        }

        private static final int END_VALUE = 34;   // characters of a value that fit beside a title

        /** A switch at the end; a tap anywhere on a row without its own action flips it (when it is enabled) */
        Setting toggle(Context c, boolean on, android.widget.CompoundButton.OnCheckedChangeListener l) {
            toggle = new Switch(c);
            toggle.setChecked(on);
            toggle.setOnCheckedChangeListener((b, x) -> { if (l != null) l.onCheckedChanged(b, x); says(); });   // the value line follows the switch (says)
            view.addView(toggle);
            if (!view.hasOnClickListeners()) {
                toggle.setFocusable(false);   // one stop for the whole row when both taps do the same thing
                view.setOnClickListener(v -> { if (toggle.isEnabled()) toggle.toggle(); });
            }
            return this;
        }

        Setting value(CharSequence s) { value.setText(s); value.setVisibility(s == null || s.length() == 0 ? View.GONE : View.VISIBLE); place(); return this; }
        /** What the setting needs before it works, in a short line of its own under the value (null: none), so the value still says what the setting does */
        Setting status(CharSequence s) { status.setText(s); status.setVisibility(s == null || s.length() == 0 ? View.GONE : View.VISIBLE); return this; }
        /** The tag on the tags' line (null: none); warn picks the warning tint (Ui.tag) */
        Setting tag(Context c, CharSequence s, boolean warn) {
            if (s == null || s.length() == 0) { tag.setVisibility(View.GONE); line(); return this; }
            tag.setText(s); styleTag(c, tag, warn); tag.setVisibility(View.VISIBLE);
            line();
            return this;
        }
        /** A fixed label before the tag (Experimental), in the warning tint (null: none) */
        Setting badge(CharSequence s) {
            badge.setText(s == null ? "" : s);
            badge.setVisibility(s == null || s.length() == 0 ? View.GONE : View.VISIBLE);
            line();
            return this;
        }
        /** The muted line under the value (null: none) */
        Setting note(CharSequence s) { note.setText(s); note.setVisibility(s == null || s.length() == 0 ? View.GONE : View.VISIBLE); return this; }

        private CharSequence onText, offText;
        /** A switch row's value line in words for each state (what On does, what Off does): it follows the switch, so it never contradicts it */
        Setting says(CharSequence on, CharSequence off) { onText = on; offText = off; says(); return this; }
        private void says() { if (toggle != null && (onText != null || offText != null)) value(toggle.isChecked() ? onText : offText); }

        /** A row that belongs to the row above it (Resolution's Window, the Upscaler's sharpness): set in, with a smaller tile */
        Setting sub() {
            Context c = view.getContext();
            view.setPaddingRelative(dp(c, 30), dp(c, 4), dp(c, 10), dp(c, 4));
            view.setMinimumHeight(dp(c, 46));
            LinearLayout.LayoutParams lp = (LinearLayout.LayoutParams) tile.getLayoutParams();
            lp.width = lp.height = dp(c, 28);
            tile.setLayoutParams(lp);
            tile.setTextSize(14);
            title.setTextSize(14);
            return this;
        }
    }

    /** Side by side when all the labels and their focus margins fit. Recheck on resize and when text grows. */
    static final class RadioRow extends android.widget.RadioGroup {
        RadioRow(Context c) { super(c); setOrientation(HORIZONTAL); }

        @Override protected void onMeasure(int widthSpec, int heightSpec) {
            int room = MeasureSpec.getSize(widthSpec) - getPaddingLeft() - getPaddingRight();
            boolean bounded = MeasureSpec.getMode(widthSpec) != MeasureSpec.UNSPECIFIED;
            for (int i = 0; i < getChildCount() && bounded && room >= 0; i++) {
                View child = getChildAt(i);
                if (child.getVisibility() == GONE) continue;
                child.measure(MeasureSpec.UNSPECIFIED, MeasureSpec.UNSPECIFIED);
                LayoutParams lp = (LayoutParams) child.getLayoutParams();
                room -= child.getMeasuredWidth() + lp.leftMargin + lp.rightMargin;
            }
            setOrientation(bounded && room < 0 ? VERTICAL : HORIZONTAL);
            super.onMeasure(widthSpec, heightSpec);
        }
    }

    /** A choice of a few words side by side in one rounded track (Recommended | Custom): the picked one on banana yellow. pick gets the index when the player picks another */
    static final class Segmented extends LinearLayout {
        private final TextView[] items;
        private int selected;

        Segmented(Context c, String[] labels, int sel, java.util.function.IntConsumer pick) {
            super(c);
            setOrientation(HORIZONTAL);
            setBackground(round(col(c, R.color.bn_tint), dp(c, 14), col(c, R.color.bn_card_stroke), dp(c, 1)));
            int p = dp(c, 3);
            setPadding(p, p, p, p);
            items = new TextView[labels.length];
            for (int k = 0; k < labels.length; k++) {
                int i = k;
                TextView t = text(c, labels[k], 14, R.color.bn_text, 700);
                t.setGravity(Gravity.CENTER);
                t.setSingleLine(true);
                t.setEllipsize(TextUtils.TruncateAt.END);
                t.setMinHeight(dp(c, 40));
                t.setPadding(dp(c, 10), 0, dp(c, 10), 0);
                t.setClickable(true);
                t.setFocusable(true);
                t.setOnClickListener(v -> { if (i != selected) { select(i); pick.accept(i); } });
                items[k] = t;
                addView(t, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
            }
            select(sel);
        }

        void select(int k) {
            selected = k;
            Context c = getContext();
            for (int i = 0; i < items.length; i++) {
                boolean on = i == k;
                items[i].setBackground(on ? round(col(c, R.color.bn_banana), dp(c, 11), 0, 0) : ripple(c, round(Color.TRANSPARENT, dp(c, 11), 0, 0)));
                items[i].setTextColor(col(c, on ? R.color.bn_on_banana : R.color.bn_text_2));
                items[i].setSelected(on);
            }
        }
    }

    /**
     * A page's tabs under its header (a game's page: Performance, Saves, Storage): the words in a row that scrolls sideways when they do not fit, the current
     * one in the accent over a short bar, a hairline under them all. pick gets the index when the player picks another
     */
    static LinearLayout tabs(Context c, String[] labels, int sel, java.util.function.IntConsumer pick) {
        LinearLayout out = new LinearLayout(c);
        out.setOrientation(LinearLayout.VERTICAL);
        android.widget.HorizontalScrollView hs = new android.widget.HorizontalScrollView(c);
        hs.setFocusable(false);
        hs.setHorizontalScrollBarEnabled(false);
        hs.setOverScrollMode(View.OVER_SCROLL_NEVER);
        LinearLayout row = row(c);
        for (int k = 0; k < labels.length; k++) {
            int i = k;
            boolean on = k == sel;
            LinearLayout tab = new LinearLayout(c);
            tab.setOrientation(LinearLayout.VERTICAL);
            TextView t = text(c, labels[k], 14, on ? R.color.bn_accent : R.color.bn_text_2, on ? 700 : 600);
            t.setSingleLine(true);
            t.setGravity(Gravity.CENTER);
            t.setPadding(dp(c, 7), dp(c, 10), dp(c, 7), dp(c, 8));
            tab.addView(t);
            View bar = new View(c);
            bar.setBackground(round(col(c, R.color.bn_accent), dp(c, 2), 0, 0));
            bar.setVisibility(on ? View.VISIBLE : View.INVISIBLE);
            LinearLayout.LayoutParams bl = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(c, 3));
            bl.leftMargin = bl.rightMargin = dp(c, 8);
            tab.addView(bar, bl);
            tab.setBackground(ripple(c, round(Color.TRANSPARENT, dp(c, 10), 0, 0)));
            tab.setClickable(true);
            tab.setFocusable(true);
            tab.setSelected(on);
            tab.setContentDescription(Tx.s(on ? R.string.common_tab_selected : R.string.common_tab, labels[k]));
            tab.setOnClickListener(v -> { if (i != sel) pick.accept(i); });
            row.addView(tab, wrap());
        }
        hs.addView(row);
        out.addView(hs, fill());
        out.addView(divider(c));
        return out;
    }

    /** One entry of a page's side rail (wide screens: the sections of Game settings): an emoji and a label, the current one on the tint in the accent */
    static TextView navItem(Context c, String emoji, CharSequence label, boolean selected, View.OnClickListener l) {
        TextView t = text(c, emoji + "   " + label, 15, selected ? R.color.bn_accent : R.color.bn_text, selected ? 700 : 600);
        t.setMaxLines(2);   // a long name in another language wraps (German "Dateien und Einrichtung")
        android.text.SpannableString words = new android.text.SpannableString(t.getText());
        words.setSpan(new android.text.style.LeadingMarginSpan.Standard(0, Math.round(t.getPaint().measureText(emoji + "   "))), 0, words.length(), 0);   // its second line under the words
        t.setText(words);
        t.setEllipsize(TextUtils.TruncateAt.END);
        t.setGravity(Gravity.CENTER_VERTICAL);
        t.setMinHeight(dp(c, 46));
        t.setPadding(dp(c, 14), 0, dp(c, 12), 0);
        t.setBackground(ripple(c, round(selected ? col(c, R.color.bn_tint) : Color.TRANSPARENT, dp(c, 12), 0, 0)));
        t.setClickable(true);
        t.setFocusable(true);
        t.setSelected(selected);
        t.setContentDescription(label);
        t.setOnClickListener(l);
        return t;
    }

    /** A page's state chip under its header ("Adreno 840 · Qualcomm 842.44"): a leaf dot and the words, on the tint */
    static TextView statusChip(Context c, CharSequence s) {
        TextView t = text(c, "", 12, R.color.bn_text, 600);
        t.setSingleLine(true);
        t.setEllipsize(TextUtils.TruncateAt.END);
        t.setBackground(round(col(c, R.color.bn_tint), dp(c, 999), col(c, R.color.bn_card_stroke), dp(c, 1)));
        t.setPadding(dp(c, 10), dp(c, 5), dp(c, 12), dp(c, 5));
        statusChip(t, s);
        return t;
    }

    /** A state chip's words again (they become known later) */
    static void statusChip(TextView t, CharSequence s) {
        android.text.SpannableString sp = new android.text.SpannableString("●  " + s);
        sp.setSpan(new android.text.style.ForegroundColorSpan(col(t.getContext(), R.color.bn_leaf)), 0, 1, 0);
        t.setText(sp);
        t.setContentDescription(s);
    }

    /** A small rounded tag (a row's "Recommended" or "Changed"): the accent on the tint, or with warn the danger colour on the warning tint; both read in light and dark */
    static TextView tag(Context c, CharSequence s, boolean warn) {
        TextView t = text(c, s, 11, R.color.bn_accent, 700);
        t.setSingleLine(true);
        t.setPadding(dp(c, 8), dp(c, 2), dp(c, 8), dp(c, 2));
        styleTag(c, t, warn);
        return t;
    }
    private static void styleTag(Context c, TextView t, boolean warn) {
        t.setTextColor(col(c, warn ? R.color.bn_danger : R.color.bn_accent));
        t.setBackground(round(col(c, warn ? R.color.bn_warn_tint : R.color.bn_tint), dp(c, 999), 0, 0));
    }

    // ---- Dialogs ----

    static final int DIALOG_EDGE = 24;   // the framework's own dialog padding (title, message, buttons): the content of every dialog starts at the same edge

    /** A dialog whose content scrolls (a short screen, the folded phone, landscape): every custom dialog view goes through here */
    static AlertDialog.Builder sheet(Activity a, CharSequence title, View content) { return new PadFocus.Builder(a).setTitle(title).setView(scrolled(a, content)); }

    /** A choice dialog that says under its title what the setting does (about; null: the title alone), so the setting's row can stay at its name and its value */
    static AlertDialog.Builder choice(Activity a, CharSequence title, CharSequence about) {
        AlertDialog.Builder b = new PadFocus.Builder(a);
        if (about == null || about.length() == 0) return b.setTitle(title);
        LinearLayout top = new LinearLayout(a);
        top.setOrientation(LinearLayout.VERTICAL);
        top.setPadding(dp(a, DIALOG_EDGE), dp(a, 20), dp(a, DIALOG_EDGE), dp(a, 4));
        TextView t = text(a, title, 20, R.color.bn_text, 700);
        t.setAccessibilityHeading(true);
        top.addView(t);
        add(top, small(a, about), 6);
        return b.setCustomTitle(top);
    }

    /** The same under a game: its cover beside the title and one line on what this is about */
    static AlertDialog.Builder sheet(Activity a, View cover, CharSequence title, CharSequence sub, View content) {
        LinearLayout top = row(a);
        top.setPadding(dp(a, DIALOG_EDGE), dp(a, 20), dp(a, DIALOG_EDGE), dp(a, 12));
        top.addView(cover);
        LinearLayout words = new LinearLayout(a);
        words.setOrientation(LinearLayout.VERTICAL);
        words.setPaddingRelative(dp(a, 14), 0, 0, 0);
        TextView t = text(a, title, 20, R.color.bn_text, 700);
        t.setMaxLines(2);
        t.setEllipsize(TextUtils.TruncateAt.END);
        t.setAccessibilityHeading(true);
        words.addView(t);
        if (sub != null && sub.length() > 0) add(words, small(a, sub), 2);
        top.addView(words, weight());
        return new PadFocus.Builder(a).setCustomTitle(top).setView(scrolled(a, content));
    }

    private static ScrollView scrolled(Activity a, View content) {
        ScrollView sv = new ScrollView(a);
        sv.setFocusable(false);
        sv.setFillViewport(true);
        sv.setClipToPadding(false);
        int p = dp(a, DIALOG_EDGE);
        content.setPadding(p, dp(a, 4), p, dp(a, 8));
        if (content instanceof ViewGroup) for (int i = 0; i < ((ViewGroup) content).getChildCount(); i++) {   // a setting's row brings its own side padding: not here
            View row = ((ViewGroup) content).getChildAt(i);
            if (row.getTag() == Setting.class) row.setPadding(0, row.getPaddingTop(), 0, row.getPaddingBottom());
        }
        sv.addView(content);
        return sv;
    }

    /**
     * A dialog's options as cards to pick one of, each with what it does and how long it takes in plain sight ("Full update | Recommended | 17-31 min"): for a
     * choice that decides how long the player waits. The picked one has the accent's edge and a filled radio
     */
    static final class Choices extends LinearLayout {
        private int picked;

        Choices(Context c) { super(c); setOrientation(VERTICAL); }

        int picked() { return picked; }

        Choices option(CharSequence title, CharSequence tag, CharSequence trailing, CharSequence sub) {
            Context c = getContext();
            int me = getChildCount();
            LinearLayout r = row(c);
            r.setPadding(dp(c, 14), dp(c, 12), dp(c, 14), dp(c, 12));
            android.widget.RadioButton dot = new android.widget.RadioButton(c);
            dot.setClickable(false);
            dot.setFocusable(false);
            dot.setBackground(null);
            dot.setMinWidth(0);
            dot.setMinimumWidth(0);
            dot.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
            r.addView(dot, wrap());
            LinearLayout words = new LinearLayout(c);
            words.setOrientation(VERTICAL);
            words.setPaddingRelative(dp(c, 10), 0, 0, 0);
            LinearLayout first = row(c);
            TextView t = text(c, title, 16, R.color.bn_text, 700);
            first.addView(t);
            if (tag != null) {
                LinearLayout.LayoutParams lp = wrap();
                lp.setMarginStart(dp(c, 8));
                first.addView(Ui.tag(c, tag, false), lp);
            }
            first.addView(spacer(c));
            if (trailing != null) first.addView(text(c, trailing, 14, R.color.bn_text, 600));
            words.addView(first, fill());
            if (sub != null) Ui.add(words, small(c, sub), 2);
            r.addView(words, weight());
            r.setFocusable(true);
            r.setClickable(true);
            r.setOnClickListener(v -> pick(me));
            r.setContentDescription(title + (tag == null ? "" : ", " + tag) + (trailing == null ? "" : ", " + trailing) + (sub == null ? "" : ". " + sub));
            Ui.add(this, r, 8);
            pick(picked);
            return this;
        }

        void pick(int k) {
            picked = k;
            Context c = getContext();
            for (int i = 0; i < getChildCount(); i++) {
                boolean on = i == k;
                LinearLayout r = (LinearLayout) getChildAt(i);
                ((android.widget.RadioButton) r.getChildAt(0)).setChecked(on);
                r.setSelected(on);
                r.setStateDescription(on ? Tx.s(R.string.common_selected) : null);
                r.setBackground(ripple(c, round(on ? col(c, R.color.bn_tint) : Color.TRANSPARENT, dp(c, 16), col(c, on ? R.color.bn_banana_deep : R.color.bn_card_stroke), dp(c, on ? 2 : 1))));
            }
        }
    }

    /**
     * A dialog over the running game: the launcher's look, always the dark one (the panel and the picture behind it are dark, whatever the phone's mode). The game's
     * screen has the system's theme, whose dialogs look like another app's
     */
    static AlertDialog.Builder gameDialog(Activity a) {
        android.view.ContextThemeWrapper c = new android.view.ContextThemeWrapper(a, R.style.Theme_Banana_Dialog);
        android.content.res.Configuration night = new android.content.res.Configuration();
        night.uiMode = android.content.res.Configuration.UI_MODE_NIGHT_YES;
        c.applyOverrideConfiguration(night);
        return new PadFocus.Builder(c, R.style.Theme_Banana_Dialog);
    }

    /** Shows a dialog whose neutral button opens the box `more` at the end of its content (and then goes) in place of closing the dialog */
    static AlertDialog showWithMore(AlertDialog.Builder b, View more) {
        more.setVisibility(View.GONE);
        AlertDialog d = b.setNeutralButton(Tx.s(R.string.common_more_options), null).show();
        Button n = d.getButton(AlertDialog.BUTTON_NEUTRAL);
        if (n != null) n.setOnClickListener(v -> {
            more.setVisibility(View.VISIBLE);
            n.setVisibility(View.INVISIBLE);   // its place stays, so the other buttons do not move
            more.post(() -> more.requestRectangleOnScreen(new android.graphics.Rect(0, 0, more.getWidth(), more.getHeight()), false));
            java.util.ArrayList<View> l = PadFocus.focusables(more);
            if (!more.isInTouchMode() && !l.isEmpty()) l.get(0).requestFocus();   // a controller goes on in what just opened
        });
        return d;
    }

    /**
     * Asks before something is deleted or forgotten: what goes and what stays, in the message; the yes button in the danger color, Cancel the default.
     */
    static void confirmDanger(Activity a, String title, CharSequence message, String yes, Runnable r) {
        AlertDialog d = new PadFocus.Builder(a).setTitle(title).setMessage(message)
                .setPositiveButton(yes, (x, w) -> r.run()).setNegativeButton(Tx.s(R.string.common_cancel), null).create();
        d.show();
        danger(d);
    }

    /** The same, with what goes and what stays as two lists (null or empty: that list is left out) and a line under them */
    static void confirmDanger(Activity a, String title, java.util.List<String> gone, java.util.List<String> kept, CharSequence note, String yes, Runnable r) {
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        listed(box, Tx.s(R.string.danger_deleted), R.color.bn_danger, gone);
        listed(box, Tx.s(R.string.danger_kept), R.color.bn_leaf, kept);
        if (note != null && note.length() > 0) add(box, small(a, note), box.getChildCount() == 0 ? 0 : 12);
        AlertDialog d = sheet(a, title, box).setPositiveButton(yes, (x, w) -> r.run()).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
        danger(d);
    }

    private static void listed(LinearLayout box, String label, int color, java.util.List<String> items) {
        if (items == null || items.isEmpty()) return;
        add(box, status(box.getContext(), label, color), box.getChildCount() == 0 ? 0 : 12);
        for (String s : items) add(box, body(box.getContext(), s), 3);
    }

    /**
     * Something the player waits for: a title, what is being done, a bar (moving until step names a count), Stop, and Continue in background, which only closes it. It appears
     * after a moment, so work that is done at once shows nothing. close and the constructor on the main thread; step from any
     */
    static final class Working {
        volatile boolean stopped;
        private final AlertDialog d;
        private final TextView line;
        private final ProgressBar bar;
        private final android.os.Handler h = new android.os.Handler(android.os.Looper.getMainLooper());
        private boolean over;

        /** background: the work may go on without the dialog (a folder scan); a check that ends in a question has Stop only */
        Working(Activity a, String title, String what, boolean background) {
            LinearLayout box = new LinearLayout(a);
            box.setOrientation(LinearLayout.VERTICAL);
            line = small(a, what);
            line.setMaxLines(2);
            line.setEllipsize(TextUtils.TruncateAt.MIDDLE);
            box.addView(line, fill());
            bar = progress(a);
            bar.setIndeterminate(true);
            bar.setIndeterminateTintList(ColorStateList.valueOf(col(a, R.color.bn_banana_deep)));
            add(box, bar, 12, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(a, 8)));
            AlertDialog.Builder b = sheet(a, title, box).setNegativeButton(Tx.s(R.string.scan_stop), (x, w) -> stopped = true);
            if (background) b.setPositiveButton(Tx.s(R.string.scan_background), null);
            else b.setOnCancelListener(x -> stopped = true);   // Back is Stop
            d = b.create();
            d.setCanceledOnTouchOutside(false);
            h.postDelayed(() -> { if (!over && !a.isFinishing() && !a.isDestroyed()) d.show(); }, 400);
        }

        void step(String what, int done, int total) {
            h.post(() -> {
                line.setText(Tx.s(R.string.scan_checked, done, total) + "\n" + what);
                bar.setIndeterminate(false);
                bar.setMax(total);
                bar.setProgress(done);
            });
        }

        void close() { over = true; if (d.isShowing()) d.dismiss(); }
    }

    /** A shown dialog whose yes deletes or stops something: that button in the danger colour, the focus on the other one */
    static void danger(AlertDialog d) {
        Button b = d.getButton(AlertDialog.BUTTON_POSITIVE);
        if (b != null) {
            b.setTextColor(col(b.getContext(), R.color.bn_danger));
            b.setBackgroundResource(R.drawable.bn_button_danger);
        }
        Button n = d.getButton(AlertDialog.BUTTON_NEGATIVE);
        if (n != null) n.requestFocus();
    }
}
