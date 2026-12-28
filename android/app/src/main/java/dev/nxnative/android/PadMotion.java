package dev.nxnative.android;

import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.os.Handler;
import android.os.HandlerThread;
import android.view.InputDevice;

import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * A gamepad's own motion sensors (a DualSense's gyroscope and accelerometer) as the player's six-axis sensor: InputDevice.getSensorManager() of the pad (Android 12+; the
 * launcher's minSdk is 33), the samples to Native.padMotion (host: nxhost_input_motion, which takes the gyro's rest offset off and hands them to the six-axis sensor). Nothing
 * of the phone's own sensors is touched (the host's motion thread does that). A pad that gives no gyroscope (the kernel driver of its Bluetooth link does not expose it, or the
 * pad has none) gets two more checks and a check on device changes: the phone's sensors stay player 1's until controller motion arrives. Sensors run only while the screen is resumed and the game
 * is not paused, as the phone's do (GameActivity). Registered at 200 Hz, the most Android gives an app without the high-sampling-rate permission.
 */
final class PadMotion {
    private static final int PERIOD_US = 5000;
    // Nintendo's controllers (USB vendor 0x057e: Pro Controller, Joy-Con) through the kernel's hid-nintendo report the controller's own IMU frame (X toward
    // the triggers, Y to the left, Z up out of the buttons; the driver turns the right Joy-Con to match), which is the six-axis sensor's frame turned half a turn about Z:
    // yaw was right, pitch and roll came inverted (reported in Peanuts Native). X and Y of both sensors are negated, a rotation, so the accelerometer's gravity stays consistent with the gyro
    static final int NINTENDO_VENDOR = 0x057e;
    static boolean halfTurn(int vendorId) { return vendorId == NINTENDO_VENDOR; }
    private final Map<Integer, Connection> pads = new HashMap<>();   // main thread only
    private volatile HandlerThread thread;
    private volatile Handler handler;   // read by the sensor thread too
    private boolean on;

    /** One pad: its sensors, and the last accelerometer sample (the gyroscope sample is sent with it) */
    private final class Pad implements SensorEventListener {
        final int id; final String name; final SensorManager sm; final Sensor acc, gyro;
        final float s;   // -1 turns X and Y half a turn about Z (halfTurn), else 1
        private final float[] a = new float[3]; private boolean haveA, dead;   // handler thread
        Pad(int id, String name, SensorManager sm, Sensor acc, Sensor gyro, boolean halfTurn) { this.id = id; this.name = name; this.sm = sm; this.acc = acc; this.gyro = gyro; this.s = halfTurn ? -1f : 1f; }
        @Override public void onSensorChanged(SensorEvent e) {
            if (dead) return;
            if (e.sensor.getType() == Sensor.TYPE_ACCELEROMETER) { a[0] = s * e.values[0]; a[1] = s * e.values[1]; a[2] = e.values[2]; haveA = true; }
            else if (e.sensor.getType() == Sensor.TYPE_GYROSCOPE && haveA && !Native.padMotion(id, a[0], a[1], a[2], s * e.values[0], s * e.values[1], e.values[2])) {
                dead = true;   // the host takes no controller motion: stop asking
                if (handler != null) handler.post(() -> unregister(this));
            }
        }
        @Override public void onAccuracyChanged(Sensor s, int accuracy) {}
    }

    private final Handler retries = new Handler(android.os.Looper.getMainLooper());

    // Android can reuse a device ID. Each attachment owns its delayed checks, even before a Pad exists.
    private final class Connection {
        final int id;
        Pad pad;
        Connection(int id) { this.id = id; }

        void start() {
            if (pad == null) lookup(this, false);
            else if (!register(pad)) pad = null;
            if (pad != null) return;
            retries.postDelayed(() -> lookup(this, false), this, 100);
            retries.postDelayed(() -> lookup(this, true), this, 500);
        }
    }

    /** A gamepad with a player (GameActivity.padConnected) */
    void attach(int deviceId) {
        if (pads.containsKey(deviceId)) return;
        Connection c = new Connection(deviceId);
        pads.put(deviceId, c);
        if (on) c.start();
    }

    void changed(int deviceId) {
        Connection c = pads.get(deviceId);
        if (on && c != null) lookup(c, false);
    }

    private void lookup(Connection c, boolean lastCheck) {
        if (c.pad != null) return;
        int deviceId = c.id;
        InputDevice d = InputDevice.getDevice(deviceId);
        if (d == null) return;
        SensorManager sm = d.getSensorManager();
        Sensor acc = sm == null ? null : sm.getDefaultSensor(Sensor.TYPE_ACCELEROMETER), gyro = sm == null ? null : sm.getDefaultSensor(Sensor.TYPE_GYROSCOPE);
        if (acc == null || gyro == null) {
            if (!lastCheck) return;
            List<Sensor> all = sm == null ? null : sm.getSensorList(Sensor.TYPE_ALL);
            Native.note("padmotion: " + d.getName() + " has no " + (gyro == null ? "gyroscope" : "accelerometer") + " through Android (sensors: " + (all == null || all.isEmpty() ? "none" : all.size()) + ")");
            return;
        }
        boolean turn = halfTurn(d.getVendorId());
        Pad p = new Pad(deviceId, d.getName(), sm, acc, gyro, turn);
        if (!register(p)) return;
        c.pad = p;
        retries.removeCallbacksAndMessages(c);
        Native.note("padmotion: " + p.name + ": gyroscope " + gyro.getName() + ", accelerometer " + acc.getName()
                + (turn ? "; Nintendo controller: X and Y turned half a turn about Z (hid-nintendo's frame)" : ""));
    }

    /** A gamepad is gone (GameActivity.onInputDeviceRemoved) */
    void detach(int deviceId) {
        Connection c = pads.remove(deviceId);
        if (c == null) return;
        retries.removeCallbacksAndMessages(c);
        if (c.pad != null) unregister(c.pad);
    }

    /** The screen is resumed and the game runs: the sensors on */
    void resume() {
        if (on) return;
        on = true;
        for (Connection c : pads.values()) c.start();
    }

    /** The screen pauses or the game is paused: the sensors off */
    void pause() {
        if (!on) return;
        on = false;
        retries.removeCallbacksAndMessages(null);
        for (Connection c : pads.values()) if (c.pad != null) unregister(c.pad);
    }

    /** The screen goes */
    void release() {
        pause(); pads.clear();
        if (thread != null) { thread.quitSafely(); thread = null; handler = null; }
    }

    private boolean register(Pad p) {
        if (thread == null) { thread = new HandlerThread("pad motion"); thread.start(); handler = new Handler(thread.getLooper()); }
        boolean a = p.sm.registerListener(p, p.acc, PERIOD_US, 0, handler), g = p.sm.registerListener(p, p.gyro, PERIOD_US, 0, handler);
        if (a && g) return true;
        // A sample needs both sensors. Drop a partial listener before trying again.
        if (a || g) unregister(p);
        Native.note("padmotion: " + p.name + ": the sensors did not register (accelerometer " + a + ", gyroscope " + g + ")");
        return false;
    }

    private void unregister(Pad p) {
        p.sm.unregisterListener(p);
    }
}
