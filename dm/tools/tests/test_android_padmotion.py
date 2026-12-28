"""Run PadMotion against a deterministic main queue and two Android input devices."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SRC = Path(__file__).resolve().parents[3] / 'android/app/src/main/java/dev/nxnative/android/PadMotion.java'

STUBS = {
    'android.os.Looper': 'public class Looper { public static Looper getMainLooper() { return new Looper(); } }',
    'android.os.HandlerThread': """
public class HandlerThread {
    public HandlerThread(String name) {}
    public void start() {}
    public Looper getLooper() { return new Looper(); }
    public boolean quitSafely() { return true; }
}""",
    'android.os.Handler': """
import java.util.ArrayList;
public class Handler {
    public Handler(Looper looper) {}
    private record Task(Runnable work, Object token, long due) {}
    private static final ArrayList<Task> tasks = new ArrayList<>();
    private static long now;
    public boolean post(Runnable work) { work.run(); return true; }
    public boolean postDelayed(Runnable work, long delay) { return postDelayed(work, null, delay); }
    public boolean postDelayed(Runnable work, Object token, long delay) {
        tasks.add(new Task(work, token, now + delay));
        return true;
    }
    public void removeCallbacksAndMessages(Object token) { tasks.removeIf(t -> token == null || token == t.token); }
    public static void advance(long ms) {
        now += ms;
        for (Task t : new ArrayList<>(tasks)) if (t.due <= now && tasks.remove(t)) t.work.run();
    }
}""",
    'android.hardware.Sensor': """
public record Sensor(int type) {
    public static final int TYPE_ACCELEROMETER = 1, TYPE_GYROSCOPE = 4, TYPE_ALL = -1;
    public int getType() { return type; }
    public String getName() { return "sensor"; }
}""",
    'android.hardware.SensorEvent': 'public class SensorEvent { public Sensor sensor; public float[] values; }',
    'android.hardware.SensorEventListener': """
public interface SensorEventListener {
    void onSensorChanged(SensorEvent event);
    void onAccuracyChanged(Sensor sensor, int accuracy);
}""",
    'android.hardware.SensorManager': """
import java.util.List;
public class SensorManager {
    public boolean available;
    public int reject, active, attempts;
    public Sensor getDefaultSensor(int type) { return available ? new Sensor(type) : null; }
    public List<Sensor> getSensorList(int type) { return List.of(); }
    public boolean registerListener(SensorEventListener listener, Sensor sensor, int period, int latency, android.os.Handler handler) {
        attempts++;
        if (reject == -1 || sensor.type() == reject) return false;
        active++;
        return true;
    }
    public void unregisterListener(SensorEventListener listener) { active = 0; }
}""",
    'android.view.InputDevice': """
import android.hardware.SensorManager;
public class InputDevice {
    private static final InputDevice[] devices = new InputDevice[3];
    public static InputDevice getDevice(int id) { return devices[id]; }
    public InputDevice(int id) { devices[id] = this; }
    private final SensorManager sensors = new SensorManager();
    public SensorManager getSensorManager() { return sensors; }
    public int getVendorId() { return 0; }
    public String getName() { return "pad"; }
}""",
    'dev.nxnative.android.Native': """
class Native {
    static void note(String text) {}
    static boolean padMotion(int id, float... sample) { return true; }
}""",
}

TEST = """
import android.hardware.SensorManager;
import android.os.Handler;
import android.view.InputDevice;
public class MotionTest {
    public static void main(String[] args) {
        PadMotion motion = new PadMotion();
        motion.resume();
        new InputDevice(1);
        SensorManager b = new InputDevice(2).getSensorManager();
        motion.attach(1);
        motion.attach(2);
        Handler.advance(50);
        motion.detach(1);
        SensorManager a = new InputDevice(1).getSensorManager();
        motion.attach(1);
        a.available = b.available = true;
        Handler.advance(50);
        assert a.attempts == 0 : "old timer reached a replacement controller";
        assert b.active == 2 : "second controller lost its retry";
        motion.changed(2);
        assert b.attempts == 2 : "duplicate registration";
        a.reject = Integer.parseInt(args[0]);
        Handler.advance(50);
        assert a.attempts > 0 && a.active == 0 : "partial registration left a listener";
        a.reject = 0;
        Handler.advance(400);
        assert a.active == 2 : "failed registration was never retried";
        motion.pause();
        assert a.active == 0 && b.active == 0;
        motion.detach(2);
        motion.attach(2);
        motion.changed(2);
        assert b.active == 0 : "registered while paused";
        a.reject = Integer.parseInt(args[0]);
        motion.resume();
        assert a.active == 0 && b.active == 2 : "resume did not isolate registration failure";
        a.reject = 0;
        Handler.advance(100);
        assert a.active == 2 && b.active == 2 : "resume did not retry";
        motion.detach(1);
        a.available = false;
        motion.attach(1);
        Handler.advance(500);
        a.available = true;
        motion.changed(1);
        assert a.active == 2 : "late device change ignored";
        motion.detach(1);
        a.available = false;
        motion.attach(1);
        motion.release();
        a.available = true;
        Handler.advance(500);
        assert a.active == 0 && b.active == 0;
    }
}"""


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class PadMotionJvm(unittest.TestCase):
    def test_reconnect(self):
        with tempfile.TemporaryDirectory() as d:
            sources = [SRC]
            for name, body in {**STUBS, 'dev.nxnative.android.MotionTest': TEST}.items():
                package, _, cls = name.rpartition('.')
                src = Path(d) / (cls + '.java')
                src.write_text(f'package {package};\n{body}\n', encoding='utf-8')
                sources.append(src)
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', d, *sources], check=True)
            for rejected in ('1', '4', '-1'):
                with self.subTest(sensor=rejected):
                    subprocess.run(['java', '-ea', '-cp', d, 'dev.nxnative.android.MotionTest', rejected], check=True)
