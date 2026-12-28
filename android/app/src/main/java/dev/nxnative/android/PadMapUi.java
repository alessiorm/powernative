package dev.nxnative.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.hardware.input.InputManager;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.function.Consumer;

/**
 * The Button mapping editor (PadMap): a row per Switch button with the controller button that presses it, plus quick Switch / Xbox face-layout presets;
 * a tap waits for a press on the controller ("press a button") and puts that button there, swapping with the one it replaces. Save stores the map (DM_PAD_MAP
 * for the next start, or per connected controller via Prefs.padMapForDevice), Reset to default drops it. Settings has the default for every game (and any
 * connected controllers); a game's own (Game settings) wins unless a controller has its own saved mapping. The on-screen controls are not changed.
 */
final class PadMapUi {
    private PadMapUi() {}

    private static final class DevChoice {
        final String key, name;
        DevChoice(String key, String name) { this.key = key; this.name = name; }
    }

    private static List<DevChoice> connectedDevices(Context c) {
        InputManager im = (InputManager) c.getSystemService(Context.INPUT_SERVICE);
        if (im == null) return java.util.Collections.emptyList();
        Map<String, String> byKey = new LinkedHashMap<>();
        for (int id : im.getInputDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (!GameActivity.gamepadLike(d)) continue;
            String key = PadMap.deviceKey(d.getVendorId(), d.getProductId(), d.getName());
            if (key.isEmpty() || byKey.containsKey(key)) continue;
            String n = d.getName();
            byKey.put(key, n != null && !n.isEmpty() ? n : key);
        }
        List<DevChoice> out = new ArrayList<>(byKey.size());
        for (Map.Entry<String, String> e : byKey.entrySet()) out.add(new DevChoice(e.getKey(), e.getValue()));
        return out;
    }

    /** Settings › Button mapping: global default, or pick a connected controller when any is attached */
    static void forDefault(Activity a, Runnable done) {
        List<DevChoice> devs = connectedDevices(a);
        if (devs.isEmpty()) {
            editGlobal(a, done);
            return;
        }
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(Ui.small(a, Tx.s(R.string.game_mapping_pick_controller)));
        AlertDialog[] holder = new AlertDialog[1];
        Ui.Setting all = new Ui.Setting(a, "🕹️", Tx.s(R.string.game_mapping_all_controllers), v -> {
            if (holder[0] != null) holder[0].dismiss();
            editGlobal(a, done);
        }).value(PadMap.summary(Prefs.padMap(a))).chevron(a);
        Ui.add(box, all.view, 0);
        for (DevChoice dc : devs) {
            boolean own = Prefs.hasPadMapForDevice(a, dc.key);
            String val = own ? PadMap.summary(Prefs.padMapForDevice(a, dc.key)) : Tx.s(R.string.game_mapping_all_controllers);
            Ui.Setting row = new Ui.Setting(a, "🎮", dc.name, v -> {
                if (holder[0] != null) holder[0].dismiss();
                editDevice(a, dc, done);
            }).value(val).chevron(a);
            Ui.add(box, row.view, 0);
        }
        holder[0] = Ui.sheet(a, Tx.s(R.string.common_button_mapping), box)
                .setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    private static void editGlobal(Activity a, Runnable done) {
        edit(a, Tx.s(R.string.common_button_mapping), Tx.s(R.string.game_for_every_game_without_its), Prefs.padMap(a), Prefs.xboxButtons(a) == 2 ? 2 : 0,
                spec -> { Prefs.padMapDefault(a, spec); done.run(); }, Tx.s(R.string.game_reset_to_default), () -> { Prefs.padMapDefault(a, ""); done.run(); });
    }

    private static void editDevice(Activity a, DevChoice dc, Runnable done) {
        String initial = Prefs.hasPadMapForDevice(a, dc.key) ? Prefs.padMapForDevice(a, dc.key) : Prefs.padMap(a);
        edit(a, Tx.s(R.string.game_title_for, Tx.s(R.string.common_button_mapping), dc.name),
                Tx.s(R.string.game_mapping_for_controller, dc.name), initial, Prefs.xboxButtons(a) == 2 ? 2 : 0,
                spec -> { Prefs.padMapForDevice(a, dc.key, spec); done.run(); },
                Tx.s(R.string.game_reset_to_default), () -> { Prefs.padMapForDevice(a, dc.key, null); done.run(); });
    }

    /** Game settings › Button mapping: this game's own; Reset follows Settings again */
    static void forGame(Activity a, Game g, Runnable done) {
        String id = g.titleId;
        edit(a, Tx.s(R.string.game_title_for, Tx.s(R.string.common_button_mapping), g.name), Tx.s(R.string.game_mapping_for_game_only, g.name), Prefs.padMap(a, id),
                Prefs.xboxButtons(a, id) == 2 ? 2 : 0, spec -> { Prefs.padMap(a, id, spec); done.run(); }, Tx.s(R.string.game_reset_to_default), () -> { Prefs.padMap(a, id, null); done.run(); });
    }

    /** The value a settings row shows */
    static String label(Activity a, String titleId) {
        if (titleId == null) return PadMap.summary(Prefs.padMap(a));
        return PadMap.gameLabel(Prefs.ownPadMap(a, titleId), Prefs.padMap(a, titleId));
    }

    private static HorizontalScrollView presetBar(Activity a, PadMap m, Runnable refresh) {
        LinearLayout row = new LinearLayout(a);
        row.setOrientation(LinearLayout.HORIZONTAL);
        int gap = Ui.dp(a, 8);
        int[] ids = {R.string.game_preset_switch, R.string.game_preset_xbox, R.string.game_preset_xbox_ab};
        int[] presets = {PadMap.PRESET_SWITCH, PadMap.PRESET_XBOX_ABXY, PadMap.PRESET_XBOX_AB};
        for (int i = 0; i < ids.length; i++) {
            int preset = presets[i];
            Button b = Ui.button(a, Tx.s(ids[i]), Ui.Kind.TONAL, v -> { m.applyFacePreset(preset); refresh.run(); });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            if (i > 0) lp.setMarginStart(gap);
            row.addView(b, lp);
        }
        HorizontalScrollView hsv = new HorizontalScrollView(a);
        hsv.setFocusable(false);
        hsv.setHorizontalScrollBarEnabled(false);
        hsv.addView(row);
        return hsv;
    }

    private static void edit(Activity a, String title, String note, String spec, int labelled, Consumer<String> save, String resetName, Runnable reset) {
        PadMap m = PadMap.parse(spec, labelled);
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(Ui.small(a, note + " " + Tx.s(R.string.game_tap_a_switch_button)));
        Ui.Setting[] rows = new Ui.Setting[PadMap.SWITCH.length];
        Runnable refresh = () -> { for (int sw : PadMap.EDIT_ORDER) rows[sw].value(Tx.s(R.string.game_controller_colon, m.pressedBy(sw))); };
        box.addView(Ui.small(a, Tx.s(R.string.game_mapping_presets)));
        Ui.add(box, presetBar(a, m, refresh), Ui.dp(a, 6));
        for (int sw : PadMap.EDIT_ORDER) {
            rows[sw] = new Ui.Setting(a, "🎮", Tx.s(R.string.game_switch_button, PadMap.SWITCH_NAMES[sw]), v -> capture(a, sw, src -> { m.assign(src, sw); refresh.run(); })).chevron(a);
            Ui.add(box, rows[sw].view, 0);
        }
        refresh.run();
        Ui.sheet(a, title, box).setPositiveButton(Tx.s(R.string.game_save), (x, w) -> save.accept(m.edited() ? m.spec() : ""))
                .setNeutralButton(resetName, (x, w) -> reset.run()).setNegativeButton(Tx.s(R.string.common_cancel), null).show();
    }

    /** Waits for one controller button (a key, an analog trigger past half way, or the hat) and hands its source on; Back or Cancel ends it */
    private static void capture(Activity a, int sw, java.util.function.IntConsumer picked) {
        FrameLayout f = new FrameLayout(a);
        TextView t = Ui.small(a, Tx.s(R.string.game_press_button_for_switch, PadMap.SWITCH_NAMES[sw]));
        t.setTextSize(16);
        f.addView(t);
        f.setFocusable(true);
        f.setFocusableInTouchMode(true);
        AlertDialog d = Ui.sheet(a, Tx.s(R.string.game_switch_button, PadMap.SWITCH_NAMES[sw]), f).setNegativeButton(Tx.s(R.string.common_cancel), null).create();
        boolean[] done = {false};
        java.util.function.IntConsumer take = src -> {
            if (done[0] || src < 0) return;
            done[0] = true;
            picked.accept(src);
            d.dismiss();
        };
        d.setOnKeyListener((x, code, e) -> {   // before the dialog's views: the D-pad would move the focus, B would close it
            int src = PadMap.sourceOfKey(code);
            if (src < 0) return false;   // Back, a keyboard key: the dialog's own
            if (e.getAction() == KeyEvent.ACTION_UP) take.accept(src);
            return true;
        });
        f.setOnGenericMotionListener((v, e) -> {
            if ((e.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK || e.getAction() != MotionEvent.ACTION_MOVE) return false;
            if (Math.max(e.getAxisValue(MotionEvent.AXIS_LTRIGGER), e.getAxisValue(MotionEvent.AXIS_BRAKE)) > 0.5f) take.accept(PadMap.source("BUTTON_L2"));
            else if (Math.max(e.getAxisValue(MotionEvent.AXIS_RTRIGGER), e.getAxisValue(MotionEvent.AXIS_GAS)) > 0.5f) take.accept(PadMap.source("BUTTON_R2"));
            else if (e.getAxisValue(MotionEvent.AXIS_HAT_X) < -0.5f) take.accept(PadMap.source("DPAD_LEFT"));
            else if (e.getAxisValue(MotionEvent.AXIS_HAT_X) > 0.5f) take.accept(PadMap.source("DPAD_RIGHT"));
            else if (e.getAxisValue(MotionEvent.AXIS_HAT_Y) < -0.5f) take.accept(PadMap.source("DPAD_UP"));
            else if (e.getAxisValue(MotionEvent.AXIS_HAT_Y) > 0.5f) take.accept(PadMap.source("DPAD_DOWN"));
            return true;
        });
        d.setOnShowListener(x -> f.requestFocus());
        d.show();
    }
}
