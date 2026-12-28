package dev.nxnative.android;

import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.InsetDrawable;
import android.graphics.drawable.RippleDrawable;
import android.graphics.drawable.StateListDrawable;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewTreeObserver;
import android.view.Window;
import android.widget.EditText;
import android.widget.ListView;

import java.util.ArrayList;

/**
 * A controller in the launcher, in the style of the in-game panel (SidePanel): the D-pad moves the View focus (Android's own focus search, so the tile grid moves in
 * two dimensions), A presses what has the focus (Android's confirm), B goes back one level, to the row A was pressed on (a dialog cancels, a page's rows return to its left list, a page to the one under it: MainActivity.dispatchKeyEvent,
 * the dialogs through {@link Builder}), L1 / R1 switch a game page's tabs. The focus is drawn as a frame in the app's accent colour (not touch mode, where nothing has the
 * focus): {@link #watch} for a window, the list of a choice dialog through {@link Builder}. Touch is unchanged.
 */
final class PadFocus {
    private PadFocus() {}

    static final int ROW_RADIUS_DP = 14;   // plain choices with no shape of their own

    /** Give the ring its own space before measuring the label. CompoundButton otherwise limits the
     *  touch ripple to the small indicator and leaves the last letter against the end of the view. */
    static void styleChoice(View v) {
        if (!(v instanceof android.widget.CompoundButton) || !v.isClickable() || v.getBackground() instanceof ChoiceRipple) return;
        Context c = v.getContext();
        v.setDefaultFocusHighlightEnabled(false);
        v.setBackground(new ChoiceRipple(c));
        int gap = Ui.dp(c, 8);
        v.setPaddingRelative(Math.max(gap, v.getPaddingStart()), Math.max(gap, v.getPaddingTop()),
                Math.max(Ui.dp(c, 12), v.getPaddingEnd()), Math.max(gap, v.getPaddingBottom()));
        v.setMinimumHeight(Math.max(v.getMinimumHeight(), Ui.dp(c, 44)));
    }

    static final class ChoiceRipple extends RippleDrawable {
        ChoiceRipple(Context c) {
            super(android.content.res.ColorStateList.valueOf(0x33A58A54), null, Ui.round(0xFFFFFFFF, Ui.dp(c, ROW_RADIUS_DP), 0, 0));
        }
        @Override public void setHotspotBounds(int left, int top, int right, int bottom) {}   // the whole choice
    }

    /** The press mask also defines the focus outline, including the insets on dialog buttons.
     *  Covers and profile pictures can have only a foreground selector. Its first item is their ring. */
    private static GradientDrawable shape(Drawable background, Drawable foreground) {
        Drawable d = background;
        if (d != null) d = d.getCurrent();
        if (d instanceof InsetDrawable) d = ((InsetDrawable) d).getDrawable();
        if (d instanceof RippleDrawable) d = ((RippleDrawable) d).findDrawableByLayerId(android.R.id.mask);
        if (d instanceof GradientDrawable) return (GradientDrawable) d;
        if (foreground instanceof StateListDrawable) {
            StateListDrawable states = (StateListDrawable) foreground;
            if (states.getStateCount() > 0 && states.getStateDrawable(0) instanceof GradientDrawable)
                return (GradientDrawable) states.getStateDrawable(0);
        }
        return null;
    }

    /** Two tones keep the ring visible on yellow buttons and both page colours. The panel uses its own single stroke. */
    private static Drawable frame(Context c, View target) {
        return new Frame(c, target, (c.getColor(R.color.bn_accent) & 0x00FFFFFF) | 0x26000000, 0xFFFFFFFF, 3, true);
    }

    static final class Frame extends Drawable {
        private final View target;
        private final Drawable previous;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final int fill, edge, width, inner, fallback;
        private int alpha = 255;

        Frame(Context c, View target, int fill, int edge, float strokeDp, boolean twoTone) {
            this.target = target;
            Drawable selector = target == null ? null : target.getForeground();
            previous = selector instanceof StateListDrawable && !(selector instanceof FocusFrame) ? selector : null;
            this.fill = fill;
            this.edge = edge;
            width = Ui.dp(c, strokeDp);
            inner = twoTone ? Ui.dp(c, 2) : 0;
            fallback = Ui.dp(c, ROW_RADIUS_DP);
        }

        @Override public void draw(Canvas canvas) {
            // A selector can replace its background while it keeps focus. Read the laid-out mask each time.
            GradientDrawable g = target == null ? null : shape(target.getBackground(), previous);
            Rect r = getBounds();
            if (g != null && !g.getBounds().isEmpty() && target.getBackground() instanceof InsetDrawable) r = g.getBounds();
            float limit = Math.min(r.width(), r.height()) * 0.5f;
            float radius = g == null ? fallback : g.getShape() == GradientDrawable.OVAL ? limit : g.getCornerRadius();
            radius = Math.min(radius, limit);
            layer(canvas, r, radius, fill, 0, 0);
            layer(canvas, r, radius, edge, 0, width);
            if (inner > 0) layer(canvas, r, radius, 0xFF1B1208, width, inner);
        }

        private void layer(Canvas canvas, Rect r, float radius, int color, int inset, int stroke) {
            float offset = inset + stroke * 0.5f;
            float corner = Math.max(0, radius - offset);
            paint.setStyle(stroke == 0 ? Paint.Style.FILL : Paint.Style.STROKE);
            paint.setStrokeWidth(stroke);
            paint.setColor(color);
            paint.setAlpha(android.graphics.Color.alpha(color) * alpha / 255);
            canvas.drawRoundRect(r.left + offset, r.top + offset, r.right - offset, r.bottom - offset, corner, corner, paint);
        }

        @Override public void setAlpha(int a) { alpha = a; invalidateSelf(); }
        @Override public int getAlpha() { return alpha; }
        @Override public void setColorFilter(android.graphics.ColorFilter f) { paint.setColorFilter(f); invalidateSelf(); }
        @Override public int getOpacity() { return android.graphics.PixelFormat.TRANSLUCENT; }
    }

    /** Whether a key is the controller's back button */
    static boolean isBack(int keyCode) { return keyCode == KeyEvent.KEYCODE_BUTTON_B; }

    /** The step of a tab switch for a shoulder button: -1 (L1), +1 (R1), else 0 */
    static int tabStep(int keyCode) { return keyCode == KeyEvent.KEYCODE_BUTTON_L1 ? -1 : keyCode == KeyEvent.KEYCODE_BUTTON_R1 ? 1 : 0; }

    // A view can retain focus while a dialog covers its window. A reused button can
    // also move between windows without the old window reporting a focus change.
    private static final int[] ACTIVE = {android.R.attr.state_enabled, android.R.attr.state_focused,
            android.R.attr.state_window_focused};

    static class FocusFrame extends StateListDrawable {
        FocusFrame(View view, Drawable ring) {
            addState(ACTIVE, still(view, ring));
            addState(new int[0], new android.graphics.drawable.ColorDrawable(0));
        }
    }

    /** Buttons own their focus state, including in windows without a launcher focus observer. */
    private static final class ActionFrame extends FocusFrame {
        private final View button;
        ActionFrame(View button) {
            super(button, frame(button.getContext(), button));
            this.button = button;
        }

        @Override public void draw(android.graphics.Canvas canvas) {
            if (!button.isInTouchMode() || button.getRootView().getTag() == HELD) super.draw(canvas);
        }
    }

    static void action(View button) {
        button.setDefaultFocusHighlightEnabled(false);
        button.setForeground(new ActionFrame(button));
    }

    /** Puts the frame on whatever has the focus in this window, now and from now on, and takes it off the one that lost it */
    static void watch(Window w) {
        final View decor = w.getDecorView();
        final View[] lit = new View[1];
        final Drawable[] old = new Drawable[1];
        android.view.ViewTreeObserver.OnGlobalFocusChangeListener l = (was, now) -> {
            if (lit[0] != null) { lit[0].setForeground(old[0]); lit[0] = null; old[0] = null; }
            if (now == null || now.getForeground() instanceof ActionFrame || now.isInTouchMode() && decor.getTag() != HELD || now instanceof EditText || now instanceof ListView) return;
            lit[0] = now;
            old[0] = now.getForeground();
            now.setDefaultFocusHighlightEnabled(false);
            now.setForeground(new FocusFrame(now, frame(now.getContext(), now)));
        };
        decor.getViewTreeObserver().addOnGlobalFocusChangeListener(l);
        View now = decor.findFocus();
        if (now != null) l.onGlobalFocusChanged(null, now);
    }

    /** Android creates scroll containers for dialog messages and sometimes the button bar.
     * Leave their children in the focus search, including lists, controls and editable fields. */
    private static void skipScrollContainers(View v) {
        styleChoice(v);
        if (v instanceof android.widget.ScrollView || v instanceof android.widget.HorizontalScrollView) v.setFocusable(false);
        if (v instanceof ViewGroup) {
            ViewGroup group = (ViewGroup) v;
            for (int i = 0; i < group.getChildCount(); i++) skipScrollContainers(group.getChildAt(i));
        }
    }

    /** A dialog's focus frame, on its buttons and content and on its choice list, from when its window appears (however it is shown: a builder's show() or create() and a later show()) */
    static void watch(android.app.Dialog d) {
        Window w = d.getWindow();
        if (w == null) return;
        w.getDecorView().addOnAttachStateChangeListener(new View.OnAttachStateChangeListener() {
            @Override public void onViewAttachedToWindow(View v) {
                v.removeOnAttachStateChangeListener(this);
                v.getViewTreeObserver().addOnWindowFocusChangeListener(new android.view.ViewTreeObserver.OnWindowFocusChangeListener() {
                    @Override public void onWindowFocusChanged(boolean on) {   // a view can only end touch mode in the window that has the focus
                        if (!on) return;
                        v.getViewTreeObserver().removeOnWindowFocusChangeListener(this);
                        v.post(() -> start(d, v));
                    }
                });
                skipScrollContainers(v);
                if (!(d instanceof AlertDialog)) { watch(w); return; }
                AlertDialog alert = (AlertDialog) d;
                for (int which : new int[]{AlertDialog.BUTTON_POSITIVE, AlertDialog.BUTTON_NEGATIVE, AlertDialog.BUTTON_NEUTRAL}) {
                    View button = alert.getButton(which);
                    if (button == null) continue;
                    action(button);
                }
                watch(w);
                ListView l = alert.getListView();
                if (l == null) return;   // only while the list has the focus: its last row kept the frame when the focus went on to a button
                android.graphics.drawable.StateListDrawable sel = new android.graphics.drawable.StateListDrawable();
                sel.addState(ACTIVE, frame(d.getContext(), null));
                sel.addState(new int[] {android.R.attr.state_pressed}, Ui.round(0x22FFFFFF, Ui.dp(d.getContext(), ROW_RADIUS_DP), 0, 0));
                sel.addState(new int[] {}, new android.graphics.drawable.ColorDrawable(0));
                l.setSelector(sel);
            }
            @Override public void onViewDetachedFromWindow(View v) {}
        });
    }

    private static boolean pad;   // the launcher's last input: a controller's (or a keyboard's) key, else a touch

    /** An activity's input event: which of the two is in use */
    static void used(android.view.InputEvent e) { pad = e instanceof KeyEvent; }

    /**
     * Where a controller's focus starts in a dialog that did not place it: its list on the current choice, else the first row of its content, else the safe button (Cancel),
     * so that a second A does nothing that cannot be undone. A dialog's window starts in touch mode even when a controller's A opened it, and there nothing takes the
     * focus: it opened with no frame. A text field is left alone: it opens the keyboard
     */
    private static void start(android.app.Dialog d, View decor) {
        if (!d.isShowing() || !pad || decor.findFocus() != null) return;
        AlertDialog a = d instanceof AlertDialog ? (AlertDialog) d : null;
        ListView l = a == null ? null : a.getListView();
        if (l != null && l.isShown()) {
            if (l.getCheckedItemPosition() >= 0) l.setSelection(l.getCheckedItemPosition());
            l.requestFocusFromTouch();
            return;
        }
        View[] buttons = a == null ? new View[0] : new View[] {a.getButton(AlertDialog.BUTTON_NEGATIVE), a.getButton(AlertDialog.BUTTON_POSITIVE), a.getButton(AlertDialog.BUTTON_NEUTRAL)};
        java.util.List<View> bar = java.util.Arrays.asList(buttons);
        View to = null;
        for (View v : focusables(decor)) if (to == null && v.isEnabled() && v.isClickable() && !(v instanceof EditText) && !bar.contains(v)) to = v;
        for (View b : buttons) if (to == null && b != null && b.isEnabled() && b.isShown()) to = b;
        if (to == null) return;
        to.requestFocusFromTouch();
        if (!to.isFocused()) hold(d, to);   // where the window manager keeps touch mode
    }

    private static final Object HELD = new Object();   // a window's decor tag: a controller is in use though the window is in touch mode (hold)

    /**
     * The focus on first in a dialog opened with a controller while Android is in touch mode: a stick, a hat (the AYN Thor's D-pad) and the face buttons do not end touch
     * mode, and there no button takes the focus. The dialog's views take it in touch mode too until the screen is touched, so that a tap still presses at once (a view
     * focusable in touch mode only takes the focus on its first tap)
     */
    static void hold(android.app.Dialog d, View first) {
        Window w = d.getWindow();
        if (w == null || !first.isInTouchMode()) { first.requestFocus(); return; }
        View decor = w.getDecorView();
        ArrayList<View> made = new ArrayList<>();
        for (View v : focusables(decor)) if (!v.isFocusableInTouchMode()) { v.setFocusableInTouchMode(true); made.add(v); }
        decor.setTag(HELD);
        Window.Callback cb = w.getCallback();
        w.setCallback((Window.Callback) java.lang.reflect.Proxy.newProxyInstance(PadFocus.class.getClassLoader(), new Class<?>[] {Window.Callback.class}, (p, m, args) -> {
            if (decor.getTag() == HELD && m.getName().equals("dispatchTouchEvent")) {
                decor.setTag(null);
                View f = decor.findFocus();
                for (View v : made) v.setFocusableInTouchMode(false);
                if (f != null && f.isInTouchMode()) f.clearFocus();
            }
            try { return m.invoke(cb, args); } catch (java.lang.reflect.InvocationTargetException e) { throw e.getCause(); }
        }));
        first.requestFocus();
    }

    /**
     * d as a foreground that stays on its view. A one-line label that is centered (every Ui.button) is laid out very wide and scrolled into place, and View draws a
     * foreground in the scrolled coordinates, unlike a background: the frame was drawn far outside the button, so Play, Update and Options showed no focus
     */
    static Drawable still(View v, Drawable d) {
        return new android.graphics.drawable.LayerDrawable(new Drawable[] {d}) {
            @Override public void draw(android.graphics.Canvas c) {
                int save = c.save();
                c.translate(v.getScrollX(), v.getScrollY());
                super.draw(c);
                c.restoreToCount(save);
            }
        };
    }

    /** Every focusable view under root, in focus order */
    static ArrayList<View> focusables(View root) {
        ArrayList<View> l = new ArrayList<>();
        root.addFocusables(l, View.FOCUS_FORWARD, View.FOCUSABLES_ALL);   // getFocusables leaves out, in touch mode, every view that does not take the focus there
        return l;
    }

    /** The view a page opens its focus on: the selected one (a tab), else the first */
    static View first(ArrayList<View> l) {
        for (View v : l) if (v.isSelected()) return v;
        return l.isEmpty() ? null : l.get(0);
    }

    /** Read long dialog text without moving the selector off the buttons below it. */
    private static boolean pageText(View v, int direction) {
        if (!v.isShown()) return false;
        if (v instanceof android.widget.ScrollView && !v.hasFocus() && v.canScrollVertically(direction)) {
            ((android.widget.ScrollView) v).smoothScrollBy(0, direction * v.getHeight() * 4 / 5);
            return true;
        }
        if (v instanceof ViewGroup) {
            ViewGroup group = (ViewGroup) v;
            for (int i = 0; i < group.getChildCount(); i++)
                if (pageText(group.getChildAt(i), direction)) return true;
        }
        return false;
    }

    /** An AlertDialog builder whose dialogs work with a controller: B cancels, the focus frame shows, a choice list shows its selection */
    static class Builder extends AlertDialog.Builder {
        private boolean cancelable = true;

        Builder(Context c) { super(c); }
        Builder(Context c, int theme) { super(c, theme); }

        @Override public AlertDialog.Builder setCancelable(boolean on) { cancelable = on; return super.setCancelable(on); }

        @Override public AlertDialog create() {
            AlertDialog d = super.create();
            boolean can = cancelable;
            d.setOnKeyListener((di, k, e) -> {
                used(e);
                int page = k == KeyEvent.KEYCODE_PAGE_UP ? -1 : k == KeyEvent.KEYCODE_PAGE_DOWN ? 1 : tabStep(k);
                if (page != 0 && e.getAction() == KeyEvent.ACTION_DOWN && !(d.getCurrentFocus() instanceof EditText)
                        && pageText(d.getWindow().getDecorView(), page)) return true;
                if (!isBack(k)) return false;
                if (can && e.getAction() == KeyEvent.ACTION_UP) di.cancel();   // cancel() closes a dialog that is not cancelable too
                return true;
            });
            watch(d);
            return d;
        }
    }
}
