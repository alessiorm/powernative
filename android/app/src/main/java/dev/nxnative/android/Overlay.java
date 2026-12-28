package dev.nxnative.android;

import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.BatteryManager;
import android.os.PowerManager;
import android.os.SystemClock;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.style.ForegroundColorSpan;
import android.text.style.RelativeSizeSpan;
import android.text.style.StyleSpan;
import android.view.View;
import android.view.ViewGroup;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Objects;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * The overlay's top-right text over the game (GameActivity polls it twice a second while the overlay is on; nothing is read while it is off): the frame rate and frame
 * time (nxhost_fps), the throttle dot, the GPU's time a frame (nxhost_fps), the CPU clock caps, the battery and the memory (MemText: the game process's VmRSS and
 * the phone's RAM in use, read every 2 s on a thread of its own). The text is drawn into a bitmap when it changes and handed to the host, whose present draws it into
 * the game's own images (Block, nxhost_overlay_set): Android views over the SurfaceView made the app's window draw a new buffer on the GPU at every change and the
 * compositor take a second changing layer, which cost a GPU-bound game frames (issue #34). The views show it only where the present does not. Each item has its own
 * switch (Prefs.overlayItem), all on by default, under the master switch (Prefs.overlay). The build tag top left is one of them too (GameActivity), on by default
 * like the rest, so screenshots and recordings name their build; the log's first line names it either way.
 *
 * <p>The throttle dot, worst of three readings:
 * <ul>
 * <li>red: thermal status MODERATE or worse (PowerManager.getCurrentThermalStatus() >= 2), or thermal headroom >= 1.0 (getThermalHeadroom(10): 1.0 is SEVERE, where the system
 *     throttles hard), or the main CPU cluster capped below 65 % of its top clock;</li>
 * <li>yellow: thermal status LIGHT (1), or headroom >= 0.85 (the PNM-N49 sits at 0.69-0.75 with full clocks), or the main cluster capped below 85 %;</li>
 * <li>green otherwise; grey when nothing could be read.</li>
 * </ul>
 * The main cluster is the cpufreq policy with the most cores (the one the game's threads run on), its cap scaling_max_freq / cpuinfo_max_freq. On the Honor PNM-N49
 * (cpu0-5 up to 3.63 GHz, cpu6-7 up to 4.61 GHz) the game runs 30 fps with the main cluster at 2.5 GHz or more and drops to 20 fps at the 2.0-2.23 GHz caps (55-61 %)
 * the phone sets once warm, while the thermal status still reads 1: that reads red. The 2.50 GHz cap (69 %) the phone keeps even when cool reads yellow.
 */
final class Overlay {
    /** The items: the Prefs key and the switch's label */
    static final String[][] ITEMS = {
            {"fps", Tx.s(R.string.game_frame_rate_and_frame_time)},
            {"throttle", Tx.s(R.string.game_throttle_dot_green_yellow_red)},
            {"gpu", Tx.s(R.string.game_gpu_time_a_frame)},
            {"cpu", Tx.s(R.string.game_cpu_clock_caps)},
            {"battery", Tx.s(R.string.game_battery_temperature_and_level)},
            {"tag", Tx.s(R.string.game_build_tag)},
            {"memory", Tx.s(R.string.game_memory_the_game_s_and)},
    };

    /** The three choices of the "Building shaders" label (Prefs.layerLabel, LayerStatus.LABEL_*), in that order */
    static String[] labelChoices() { return Tx.arr(R.array.arr_layer_label); }

    /** The short form (key "simple", on by default): one line with the frame rate and the battery's temperature; off: every item that is on, one a line. The build tag is apart */
    static boolean simple(Context c, String titleId) { return Prefs.overlayItem(c, "simple", titleId); }

    /** The master switch, the short form, and, below it, one switch per item: the main screen's dialog (titleId null: the defaults), a game's Game settings and the in-game panel (that game's own values) */
    static void rows(Context c, LinearLayout box, String masterNote, String titleId) {
        CheckBox master = new CheckBox(c);
        master.setText(Tx.s(R.string.game_show_overlay) + (masterNote != null ? masterNote : ""));
        master.setChecked(Prefs.overlay(c, titleId));
        box.addView(master);
        CheckBox brief = new CheckBox(c);
        brief.setText(Tx.s(R.string.game_overlay_simple));
        brief.setChecked(simple(c, titleId));
        brief.setEnabled(master.isChecked());
        box.addView(brief);
        List<CheckBox> items = new ArrayList<>();
        int indent = Math.round(24 * c.getResources().getDisplayMetrics().density);
        for (String[] it : ITEMS) {
            CheckBox b = new CheckBox(c);
            b.setText(it[1]);
            b.setChecked(Prefs.overlayItem(c, it[0], titleId));
            b.setEnabled(master.isChecked() && (it[0].equals("tag") || !brief.isChecked()));
            b.setOnCheckedChangeListener((v, on) -> Prefs.overlayItem(c, it[0], titleId, on));
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            lp.leftMargin = indent;
            box.addView(b, lp);
            items.add(b);
        }
        master.setOnCheckedChangeListener((v, on) -> { Prefs.overlay(c, titleId, on); brief.setEnabled(on); enable(master, brief, items); });
        brief.setOnCheckedChangeListener((v, on) -> { Prefs.overlayItem(c, "simple", titleId, on); enable(master, brief, items); });
    }

    private static void enable(CheckBox master, CheckBox brief, List<CheckBox> items) {
        for (int k = 0; k < items.size(); k++) items.get(k).setEnabled(master.isChecked() && (ITEMS[k][0].equals("tag") || !brief.isChecked()));   // the short form has its own content
    }

    // ---- Readings ----
    private static final class Cluster { String dir; int cores; long maxKHz, capKHz; }
    private final Context ctx;
    private final PowerManager power;
    private List<Cluster> clusters;   // read once: /sys/devices/system/cpu/cpufreq/policy*, main cluster first
    private int ticks, thermal = -1, level = -1, noted = -2, batLevel = -1;
    private float headroom = Float.NaN, batTemp = Float.NaN;
    private boolean charging;
    private long notedAt;
    private final float[] rate = new float[6];

    // The memory, read every 2 s on a thread of its own (ActivityManager.getMemoryInfo is a call into the system server; the UI thread only formats what it last read)
    private static ExecutorService memThread;
    private final ActivityManager am;
    private final ActivityManager.MemoryInfo memInfo = new ActivityManager.MemoryInfo();
    private final Runnable readMem = this::readMemory;
    private volatile long rss = -1, memTotal, memAvail;
    private volatile boolean memLow;

    private final String game;   // the running game (Prefs.gameOf): its own items, else the main screen's
    Overlay(Context c) { ctx = c; game = Prefs.gameOf(c); power = c.getSystemService(PowerManager.class); am = c.getSystemService(ActivityManager.class); }

    /** On the memory thread: this process's resident set (the host and the game run in it) and the phone's memory */
    private void readMemory() {
        try { rss = MemText.vmRss(new String(Files.readAllBytes(new File("/proc/self/status").toPath()), StandardCharsets.US_ASCII)); }
        catch (IOException | RuntimeException e) { rss = -1; }
        if (am == null) return;
        am.getMemoryInfo(memInfo);
        memAvail = memInfo.availMem; memLow = memInfo.lowMemory; memTotal = memInfo.totalMem;
    }

    private void askMemory() {
        if (ticks % 4 != 1 && memTotal > 0) return;   // every 2 s
        onMemoryThread(readMem);
    }

    static synchronized void onMemoryThread(Runnable task) {
        if (memThread == null) memThread = Executors.newSingleThreadExecutor(r -> { Thread t = new Thread(r, "overlay-mem"); t.setDaemon(true); return t; });
        memThread.execute(task);
    }

    private static long readLong(File f) {
        try { return Long.parseLong(new String(Files.readAllBytes(f.toPath()), StandardCharsets.US_ASCII).trim()); }
        catch (IOException | RuntimeException e) { return -1; }
    }

    private void findClusters() {
        clusters = new ArrayList<>();
        File[] ps = new File("/sys/devices/system/cpu/cpufreq").listFiles((d, n) -> n.startsWith("policy"));
        if (ps == null) return;
        for (File p : ps) {
            Cluster k = new Cluster();
            k.dir = p.getPath();
            k.maxKHz = readLong(new File(p, "cpuinfo_max_freq"));
            try { k.cores = new String(Files.readAllBytes(new File(p, "related_cpus").toPath()), StandardCharsets.US_ASCII).trim().split("\\s+").length; }
            catch (IOException | RuntimeException e) { k.cores = 1; }
            if (k.maxKHz > 0) clusters.add(k);
        }
        clusters.sort((a, b) -> a.cores != b.cores ? b.cores - a.cores : Long.compare(a.maxKHz, b.maxKHz));
    }

    private void readCpu() {
        if (clusters == null) findClusters();
        for (Cluster k : clusters) k.capKHz = readLong(new File(k.dir, "scaling_max_freq"));
    }

    private void readThermal() {
        thermal = power != null ? power.getCurrentThermalStatus() : -1;
        if (power != null && ticks % 4 == 1) headroom = power.getThermalHeadroom(10);   // NaN when asked more than about once a second: every 2 s
    }

    private void readBattery() {
        if (ticks % 4 != 1 && batLevel >= 0) return;   // every 2 s
        Intent b = ctx.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));   // the sticky broadcast: no receiver is registered
        if (b == null) return;
        int l = b.getIntExtra(BatteryManager.EXTRA_LEVEL, -1), s = b.getIntExtra(BatteryManager.EXTRA_SCALE, 100), t = b.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Integer.MIN_VALUE);
        int st = b.getIntExtra(BatteryManager.EXTRA_STATUS, -1);
        batLevel = l >= 0 && s > 0 ? l * 100 / s : -1;
        batTemp = t != Integer.MIN_VALUE ? t / 10f : Float.NaN;
        // plugged in counts: the PNM-N49 reports "discharging" on a 5 V charger that only holds the level
        charging = st == BatteryManager.BATTERY_STATUS_CHARGING || st == BatteryManager.BATTERY_STATUS_FULL || b.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) != 0;
    }

    private float mainCap() {
        if (clusters == null || clusters.isEmpty()) return Float.NaN;
        Cluster k = clusters.get(0);
        return k.capKHz > 0 ? (float) k.capKHz / k.maxKHz : Float.NaN;
    }

    /** 0 green, 1 yellow, 2 red, -1 nothing read (class comment) */
    private int level() {
        float cap = mainCap();
        if (thermal < 0 && Float.isNaN(headroom) && Float.isNaN(cap)) return -1;
        int lv = 0;
        if (thermal >= PowerManager.THERMAL_STATUS_MODERATE || headroom >= 1.0f || cap < 0.65f) lv = 2;
        else if (thermal >= PowerManager.THERMAL_STATUS_LIGHT || headroom >= 0.85f || cap < 0.85f) lv = 1;
        return lv;
    }

    private static void line(SpannableStringBuilder s, String t) { s.append(s.length() > 0 ? "\n" : "").append(t); }


    // MangoHud's default label colours: frame rate (its "engine"), GPU, CPU, RAM, battery; the bar graph is its frame time green, a bar past 50 ms (under 20 fps) red
    private static final int C_FPS = 0xFFEB5B5B, C_GPU = 0xFF2E9762, C_CPU = 0xFF2E97CB, C_RAM = 0xFFC26693, C_BAT = 0xFFFF9078, C_GRAPH = 0xFF00FF00, C_SPIKE = 0xFFF44336;
    private final float[] hist = new float[20];   // frame time (ms) of the last 20 ticks, 10 s
    private int histAt, histN;

    /** A row: the label bold in its colour, a space, the value in the text's white */
    private static void row(SpannableStringBuilder s, String label, int color, String value) {
        if (s.length() > 0) s.append('\n');
        int a = s.length();
        s.append(label);
        s.setSpan(new ForegroundColorSpan(color), a, s.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        s.setSpan(new StyleSpan(Typeface.BOLD), a, s.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        s.append(' ').append(value);
    }

    /** The frame time of the last 10 s as block characters, oldest first, scaled to the window's slowest frame (at least 50 ms, so a steady 33 ms sits mid-height) */
    private void graph(SpannableStringBuilder s) {
        final String bars = "▁▂▃▄▅▆▇█";
        float top = 50f;
        for (int i = 0; i < histN; i++) top = Math.max(top, hist[i]);
        s.append('\n');
        int start = histN < hist.length ? 0 : histAt % hist.length;
        for (int i = 0; i < histN; i++) {
            float v = hist[(start + i) % hist.length];
            int a = s.length();
            s.append(bars.charAt(Math.max(0, Math.min(7, Math.round(v / top * 7)))));
            s.setSpan(new ForegroundColorSpan(v > 50f ? C_SPIKE : C_GRAPH), a, s.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        }
    }

    /** "CPU 2.7/3.6" and a line per further cluster ("3.1/4.6 GHz"): cap / top clock in GHz, main cluster first */
    private void caps(SpannableStringBuilder s) {
        int n = 0;
        for (Cluster k : clusters) {
            if (k.capKHz <= 0) continue;
            String v = String.format(Locale.ROOT, "%.1f/%.1f", k.capKHz / 1e6, k.maxKHz / 1e6);
            if (n++ == 0) row(s, "CPU", C_CPU, v); else line(s, "    " + v);   // a further cluster under the first, past the label
        }
        if (n == 0) row(s, "CPU", C_CPU, "cap ?");
        else s.append(" GHz");
    }

    private static final int[] DOT = {0xFF4CAF50, 0xFFFFC107, 0xFFF44336};

    /** The short form: "● 60 fps · 27°C"; the dot as in the long one */
    private CharSequence brief() {
        readCpu(); readThermal(); level = level(); note(); readBattery();
        SpannableStringBuilder s = new SpannableStringBuilder("●");
        s.setSpan(new ForegroundColorSpan(level >= 0 ? DOT[level] : Color.GRAY), 0, 1, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        boolean fresh = Native.fps(rate);
        s.append(fresh ? String.format(Locale.ROOT, rate[3] == 1 ? " %.0f\u2192%.0f fps" : " %.0f fps", rate[0], rate[1]) : " -- fps");
        if (!Float.isNaN(batTemp)) s.append(String.format(Locale.ROOT, " \u00b7 %.0f°C", batTemp));
        return s;
    }

    /** The text for the top-right view, or null when no item there is on */
    CharSequence tick() {
        ticks++;
        if (simple(ctx, game)) return brief();
        boolean fps = Prefs.overlayItem(ctx, "fps", game), dot = Prefs.overlayItem(ctx, "throttle", game), gpu = Prefs.overlayItem(ctx, "gpu", game),
                cpu = Prefs.overlayItem(ctx, "cpu", game), bat = Prefs.overlayItem(ctx, "battery", game), mem = Prefs.overlayItem(ctx, "memory", game);
        if (!fps && !dot && !gpu && !cpu && !bat && !mem) return null;
        if (mem) askMemory();
        if (dot || cpu) readCpu();
        if (dot) { readThermal(); level = level(); note(); }
        if (bat) readBattery();
        boolean fresh = (fps || gpu) && Native.fps(rate);

        // A table as MangoHud draws one: a coloured three-letter label, then the values, one item a row in a fixed-width face so the numbers do not jump (GameActivity.hudText),
        // and the frame time of the last 10 s as a bar graph under the frame rate. Narrow enough for the black bar right of a 16:9 picture on a wide phone
        SpannableStringBuilder s = new SpannableStringBuilder();
        String cap = fps && fresh && rate[3] == 2 ? displayCap(Native.frameGenStatus()) : null;   // on, but the panel's refresh leaves no generated frame: not "30→30"
        if (fps || dot) {
            String v = !fps ? "" : !fresh ? "--" : cap == null && (rate[3] == 1 || rate[3] == 2) ? String.format(Locale.ROOT, "%.0f→%.0f", rate[0], rate[1]) : String.format(Locale.ROOT, "%3.0f", rate[0]);
            if (fps && fresh) v += String.format(Locale.ROOT, " %5.1fms", rate[2]);
            row(s, "FPS", C_FPS, v);
            if (dot) {
                s.append(fps ? " ●" : "●");
                s.setSpan(new ForegroundColorSpan(level >= 0 ? DOT[level] : Color.GRAY), s.length() - 1, s.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            }
        }
        if (fps && fresh) { hist[histAt++ % hist.length] = rate[2]; if (histN < hist.length) histN++; }
        if (fps && histN > 1) graph(s);
        if (fps && (rate[3] == 1 || rate[3] == 2)) row(s, "GEN", C_FPS, Lsfg.overlayWord(ctx, game));   // the engine that runs: Native FG or LSFG (the host's status, else the pick)
        if (cap != null) { row(s, "", C_FPS, "not generating"); row(s, "", C_FPS, cap); }
        if (fps && rate[3] < 0) row(s, "GEN", C_FPS, "no LSFG");
        if (gpu && fresh && rate[5] >= 0) row(s, "GPU", C_GPU, String.format(Locale.ROOT, "%5.1fms", rate[5]));
        if (cpu) caps(s);
        if (bat && batLevel >= 0)
            row(s, "BAT", C_BAT, (Float.isNaN(batTemp) ? "" : String.format(Locale.ROOT, "%.0f°C ", batTemp)) + batLevel + (charging ? "% ⚡\uFE0E" : "%"));
        if (mem && memTotal > 0) {   // the game process's resident set, then the phone's RAM in use / total, "low" in red when Android says so
            row(s, "APP", C_RAM, MemText.app(rss).substring(4));
            row(s, "RAM", C_RAM, MemText.system(memTotal, memAvail).substring(4));
            if (memLow) {
                s.append(" low");
                s.setSpan(new ForegroundColorSpan(DOT[2]), s.length() - 3, s.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            }
        }
        return s;
    }

    /** "(display at 50 Hz)" from the frame generation status when its refresh cap leaves no generated frame (vka_framegen.c: "not generating (display at 50 Hz): ..."), else null */
    static String displayCap(String status) {
        String k = "not generating (display at ";
        int i = status == null ? -1 : status.indexOf(k), j = i < 0 ? -1 : status.indexOf(')', i);
        return j < 0 ? null : status.substring(status.indexOf('(', i), j + 1);
    }

    /** The text with its colours (the dot's, "low"), so that a change of colour alone counts as a change of the text */
    static String key(CharSequence t) {
        if (!(t instanceof Spanned)) return t.toString();
        StringBuilder k = new StringBuilder(t);
        Spanned sp = (Spanned) t;
        for (ForegroundColorSpan c : sp.getSpans(0, t.length(), ForegroundColorSpan.class)) k.append('\u0000').append(sp.getSpanStart(c)).append(':').append(c.getForegroundColor());
        return k.toString();
    }

    /**
     * One block of the overlay (slot 0 the build tag top left, 1 the items top right) for the host's present, which draws it into each game image in its corner
     * (nxhost_overlay_set): drawn with a TextView styled as the on-screen one but never attached, into a bitmap kept for the next time, and handed over only when the text
     * changed. Nothing is drawn while the present does not take it (Native.overlayState() -1: DM_VK_OVERLAY=0, a failure, a host without it); the views show it then.
     */
    static final class Block {
        private final int slot;
        private final TextView view;
        private Bitmap bm;
        private Canvas canvas;
        private ByteBuffer px;
        private String key;
        private boolean sent;
        private int inL, inT, inR;   // transparent margin round the text (OverlayInset): the host draws the bitmap flush in its corner, so this keeps the text clear of a rounded one

        /** The margin (px) from the window's rounded corners and cutout (GameActivity.insetOverlay); the block is drawn again at the next host() when it changed */
        void inset(int left, int top, int right) {
            if (left == inL && top == inT && right == inR) return;
            inL = left; inT = top; inR = right;
            sent = false;
        }

        private final int padTop, padEnd;   // the top-right block: away from the Pixel 10 Pro XL's rounded corner (as GameActivity's fps view), transparent rows / columns

        Block(int slot, TextView view) {
            this.slot = slot; this.view = view;
            float dp = view.getResources().getDisplayMetrics().density;
            padTop = slot == 1 ? Math.round(22 * dp) : 0; padEnd = slot == 1 ? Math.round(26 * dp) : 0;
            // A view that is never attached has no layout params, and TextView.setText reads them (checkForRelayout): without these the first block crashed the game
            // process with a NullPointerException two seconds into play
            if (view.getLayoutParams() == null) view.setLayoutParams(new ViewGroup.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }

        /** Hands text (null: nothing in this corner) to the present. True = the present draws the overlay, so the on-screen views hide */
        boolean host(CharSequence text) {
            int st = Native.overlayState();
            if (st < 0) { sent = false; return false; }
            String k = text == null ? null : key(text);
            if (!sent || !Objects.equals(k, key)) {
                key = k;
                sent = text == null ? Native.overlaySet(slot, null, 0, 0, 0) : draw(text);
                st = Native.overlayState();
            }
            return sent && st == 1;
        }

        private boolean draw(CharSequence text) {
            view.setText(text);
            int any = View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED);
            view.measure(any, any);
            int w = view.getMeasuredWidth(), h = view.getMeasuredHeight();
            if (w <= 0 || h <= 0) return Native.overlaySet(slot, null, 0, 0, 0);
            view.layout(0, 0, w, h);
            int bw = w + inL + inR, bh = h + inT;   // the margin is empty pixels at the block's top and its side(s)
            if (bm == null || bm.getWidth() < bw || bm.getHeight() < bh) {   // a little larger than asked, so a block a few pixels wider does not need a new one
                bm = Bitmap.createBitmap(Math.max(bw + 32, bm != null ? bm.getWidth() : 0), Math.max(bh + 16, bm != null ? bm.getHeight() : 0), Bitmap.Config.ARGB_8888);
                canvas = new Canvas(bm);
                px = ByteBuffer.allocateDirect(bm.getByteCount());
            }
            bm.eraseColor(Color.TRANSPARENT);
            canvas.save();
            canvas.translate(inL, inT);
            int save = canvas.saveLayerAlpha(0, 0, w, h, Math.round(view.getAlpha() * 255));   // the view's own alpha, which its parent applies on screen
            view.draw(canvas);
            canvas.restoreToCount(save);
            canvas.restore();
            px.rewind();
            bm.copyPixelsToBuffer(px);   // premultiplied RGBA bytes, as the present blends them
            return Native.overlaySet(slot, px, bw, bh, bm.getRowBytes());
        }
    }

    /** The log gets the dot's colour and why when it changes (at most every 10 s), so a slow stretch in a log can be matched with throttling */
    private void note() {
        long now = SystemClock.elapsedRealtime();
        if (level == noted || now - notedAt < 10000) return;
        noted = level; notedAt = now;
        StringBuilder c = new StringBuilder();
        if (clusters != null) for (Cluster k : clusters) c.append(' ').append(k.capKHz / 1000).append('/').append(k.maxKHz / 1000);
        Native.note(String.format(Locale.ROOT, "[overlay] throttle %s: thermal status %d, headroom %.2f, CPU caps (MHz)%s",
                level < 0 ? "unknown" : new String[] {"green", "yellow", "red"}[level], thermal, headroom, c.length() > 0 ? c : " unreadable"));
    }
}
