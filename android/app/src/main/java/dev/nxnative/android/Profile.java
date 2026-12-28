package dev.nxnative.android;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * A game this APK runs: its profile (dm/games/&lt;title ID&gt;) was compiled into the shared libnxhost.so (build.gradle nxGames,
 * src/main/cpp/CMakeLists.txt), and what the launcher needs of it comes from build.gradle as BuildConfig.NX_PROFILES: one line per game, tab-separated: title ID,
 * name, the shader count Prepare translates, the shader inputs digest, the builds (game.tsv build rows, "version module=build ID …", ';' between builds), and, when
 * the APK has them, the readiness rows (the profile's readiness.tsv: "level|fact|min|what", ';' between rows: Readiness.parseReqs), its status row (playable or
 * bring-up, experimental when absent; dm/games/README.md "Readiness rows"), the shader delta rows (vk_delta.tsv's "from" rows: "version=count", ',' between them),
 * its "stamp" rows ("version:old SHA-256:new SHA-256", ';' between them), what Game resolution sets (resolutionEnv), the RomFS checks (romfsChecks), the GPU
 * timestamp mode (gpuTs), the default Game resolution (window), whether the game is paced or skips late frames (decoupled, floatStep, frameSkip: "1", "step" or "skip"), dynamic
 * resolution (drs), the default frame limit (fpsLimit) and whether the game's DLSS runs on the host's stand-in (dlss), and, after the vegetation flag and the
 * option rows, the 3D scene overlays (scenes), the Resolution presets (presets), the Speedhack's layers (skipLayers) and the recommended settings (recommend).
 * A game without a profile here cannot run in this APK (its host has no profile for it): the launcher says so instead of starting it.
 * No Android classes: the JVM test (android/app/src/jvmtest) runs it on the Mac.
 */
final class Profile {
    final String titleId, name, shaderInputs, builds, reqs, status;
    final int shaderTotal;
    String delta = "";   // the shader delta manifest's "from" rows: "version=shaders to translate", ',' between them (ShaderLibs.toTranslate)
    String stamp = "";   // its "stamp" rows: "version:old SHA-256:new SHA-256", ';' between them (ShaderLibs.restamp)
    String resolution = "";   // what Game resolution sets (build.gradle resolutionOf): "window", "scale:<choice>=<scale>/<console|handheld>,…" or "" (nothing: not offered)
    private String scaleLabels = "";   // optional graphics_scale label overrides, keyed by the saved choice
    private String windowChoices = "";   // game.tsv res_choice rows (build.gradle windowChoicesOf): "<choice>=<largest size>|<same choice>|…", ',' between them; "" offers every size
    String gpuTs = "submission";   // game.tsv gpu_timestamps (build.gradle gpuTsOf): "segment" or "submission", what the host does without DM_NVN_GPU_TS (Game settings › GPU timing)
    String window = "";   // game.tsv android_window (build.gradle windowOf): the default Game resolution when the player chose none (Prefs.gameWindow), "" for the main screen's
    boolean vegetationDetail;
    List<Option> options = Collections.emptyList();
    String scenes = "";   // game.tsv scene_scale rows with a scene_scale_palette, then scene_arg rows (build.gradle sceneOf): "name|label|scale|mode" or "name|label|scale|arg|arguments", ';' between them; Game settings › Resolution › Advanced › 3D scene (SceneRes.presets)
    String presets = "";   // game.tsv res_preset rows with their windows' scene_output rows (build.gradle presetsOf): "id|label|window|mode|height|outW|outH|measured", ';' between them; Game settings › Resolution (ResPresets)
    boolean steps;   // game.tsv has fps_steps rows (build.gradle stepsOf): a framework of whole fixed steps a frame, which Hold 60 fps keeps at one (Prefs.steps)
    int fpsOwn;   // game.tsv fps_own (build.gradle fpsOwnOf): the rate the game's own frame rate runs at in play, 0 when not given (Prefs.fpsOwn)
    boolean presentOnly;   // game.tsv fps_limit_present 1 (build.gradle presentOnlyOf): the frame limit only paces the presents, the game's own logic is not known to follow it (Prefs.presentOnly)
    int fpsLimit;   // game.tsv fps_limit (build.gradle fpsLimitOf): the host's frame limit by default, frames a second (0 = none); the launcher offers a frame limit for it (Prefs.limited)
    boolean drs;   // game.tsv has drs_ctl rows (build.gradle drsOf): the host can steer the game's dynamic resolution (Prefs.drsGame)
    String recommend = "";   // game.tsv recommend rows (build.gradle recommendOf): "<match>|<setting>=<value> …", ';' between them; the recommended settings per phone (Recommend, Prefs.recommended)
    String skipLayers = "";   // game.tsv skip_layers (build.gradle skipLayersOf): pixel shader keys whose draws the Speedhack setting drops (Prefs.skipLayersGame), "" = not offered
    String presetFrom = "";   // game.tsv res_preset_from rows (build.gradle presetFromOf): "<old id>=<id>", ';' between them; a stored Resolution that the profile no longer has takes the id it maps to (ResPresets.mapStored)
    boolean cheats;   // game.tsv has cheats rows (build.gradle; Prepare puts the files into the pack): Game settings › Cheats and the in-game panel's Cheats section (Cheats.java)
    boolean mods;   // game.tsv mods 1: Game settings › Mods, folders of replacement files laid over the RomFS (Mods, ModsUi)
    boolean noShaderStep;   // build.gradle noShaderStepOf: the profile has no NVN shaders and nothing for shader_split.py to read, so Prepare has no shaders step (ShaderLibs.noShaderStep)
    boolean touchMouse;   // game.tsv touch_mouse nmouse: the game reads a mouse (Nmouse); Game settings and the in-game panel offer Touch input: Virtual gamepad / Mouse / Off (TouchControls.touchInput)
    boolean profileMode;   // An explicit op_mode can be required for touch input.
    boolean highRate;   // game.tsv guest_vk high_rate (build.gradle highRateOf): a Vulkan game whose frame limit may go above 60; its list adds 120 and 90 (paceCaps)
    boolean timeOfDay;   // game.tsv time_of_day 1: a day/night cycle that follows the user clock; the Game tab gets the Time of day row (TimeOfDay)
    boolean linkPlay;   // game.tsv link_play 1: offer the opt-in phone-to-PC join settings (LinkPlay); absent means no row.
    String cameraAspects = "";   // game.tsv aspect rows (build.gradle aspectsOf): "21:9,4:3", ',' between them; picture shapes the host's own 3D camera patch follows, with no module variant (Game settings › Aspect ratio)
    String variants = "";   // game.tsv variant rows (build.gradle variantsOf): "<name>=<label>", ',' between them; a native 4:3 mod is "43=4:3" (Game settings › Aspect ratio)
    String variantMods = "";   // the modules each variant row rewrites (build.gradle variantModsOf): "<name>=<module> <module>", ';' between them; "43=main" (VariantState)

    /** The modules the profile's variant of that name rewrites (game.tsv variant row, its second cell), from this APK; empty when the profile has no such variant */
    List<String> variantModules(String name) {
        List<String> out = new ArrayList<>();
        for (String v : variantMods.split(";")) {
            int eq = v.indexOf('=');
            if (eq > 0 && v.substring(0, eq).equals(name)) for (String m : v.substring(eq + 1).split(" +")) if (!m.isEmpty()) out.add(m);
        }
        return out;
    }

    /** Whether the host's own camera patch follows a picture of this shape without the module variant (game.tsv aspect rows: the shape itself, or "screen": any shape the host follows),
     *  so the picture can be shown at that shape when the variant's modules are not in the pack */
    boolean cameraFollows(String shape) {
        List<String> rows = Arrays.asList(cameraAspects.split(","));
        return shape != null && (rows.contains(shape) || rows.contains("screen"));   // "screen": the game.tsv aspect row for any shape (ScreenShape.CHOICE; not named here, the JVM tests build Profile alone)
    }

    /** The variant whose label is w:h (a native aspect mod: "43" for "4:3"), or null when the profile has none */
    String aspectVariant(String label) {
        for (String v : variants.split(",")) { int eq = v.indexOf('='); if (eq > 0 && v.substring(eq + 1).equals(label)) return v.substring(0, eq); }
        return null;
    }

    /** The variant whose label is a shape wider than 16:9 ("219=21:9"): Screen shape plays a wider window with it (AspectHint.wideShape); null when there is none */
    String wideVariant() {
        for (String v : variants.split(",")) { int eq = v.indexOf('='); if (eq > 0 && wideLabel(v.substring(eq + 1))) return v.substring(0, eq); }
        return null;
    }

    /** Whether a label of game.tsv's variant rows is a shape wider than 16:9 ("21:9"): that variant lays out wide shapes and takes Screen shape's wide windows */
    static boolean wideLabel(String label) {
        if (label == null || !label.matches("[0-9]+:[0-9]+")) return false;
        int c = label.indexOf(':');
        return Double.parseDouble(label.substring(0, c)) / Double.parseDouble(label.substring(c + 1)) > 16.0 / 9.0;
    }
    boolean dlss;   // game.tsv has dlss_standin rows (build.gradle dlssOf): the game's DLSS runs on the host's GSR2 stand-in, with its Upscaler modes and sliders (Prefs.dlssGame)
    boolean decoupled;   // measured rate or floating-point step, both use the frame limiter
    boolean floatStep;   // the host follows the window interval until the step gate measures elapsed time
    boolean frameSkip;   // game.tsv has fps_decouple skip (decoupleOf "skip"): late frames skip their present through the game's own draw flag (Prefs.frameSkip)
    String romfsChecks = "";   // game.tsv romfs_check rows (build.gradle romfsChecksOf): "<path>|<line>|<expected or main>", ';' between them (RomfsCheck)

    /** Whether Game resolution does something for this game (its profile has window_fn, res_levels or graphics_scale rows) */
    // QueryDisplayBufferMaxResolution has discrete docked tiers. Round global choices
    // down to a supported tier, with 720p as the minimum. Original keeps the host default.
    boolean displayTiers() { return resolution.equals("display"); }

    boolean unrealResolution() { return resolution.startsWith("ue:"); }
    boolean hasResolution() { return unrealResolution() || displayTiers() || resolution.equals("window") || resolution.startsWith("window:") || resolution.startsWith("scale:"); }

    /**
     * A window_row game whose 3D scene is a part of its frame (game.tsv window_scene; resolution "window:<n>:<the game's own WxH>:<the largest WxH>", build.gradle
     * windowSceneOf): Game resolution lists the frames that give a scene of 1080, 900, 720 and 540 lines, from the largest the game's targets hold down to its own frame
     * (stored "original"), and names them by the scene. Xenoblade Chronicles X: Definitive Edition: 3840x2160, 3200x1800, 2560x1440 and its own 1920x1080 (scenes 1080p
     * to 540p). Null for any other game: the phone sizes (Prefs.WINDOWS)
     */
    String[] sceneWindows() {
        int[] f = sceneFields(); if (f == null) return null;
        java.util.List<String> out = new java.util.ArrayList<>();
        for (int sh : SCENE_LINES) {
            int h = sh * f[0], w = (int) Math.round((double) h * f[1] / f[2] / 2) * 2;
            if (h == f[2]) out.add("original"); else if (h > f[2] && h <= f[4] && w <= f[3]) out.add(w + "x" + h);
        }
        return out.isEmpty() ? null : out.toArray(new String[0]);
    }
    static final int[] SCENE_LINES = {1080, 900, 720, 540};
    /** A sceneWindows choice's name ("1080p · 3D 1920x1080, frame 3840x2160"), or null for a value that is none of them or another game */
    String sceneName(String v, boolean shortName) {
        int[] f = sceneFields(); String[] ws = sceneWindows();
        if (f == null || ws == null || v == null || !java.util.Arrays.asList(ws).contains(v)) return null;
        int fw = v.equals("original") ? f[1] : Integer.parseInt(v.substring(0, v.indexOf('x'))), fh = v.equals("original") ? f[2] : Integer.parseInt(v.substring(v.indexOf('x') + 1));
        String p = fh / f[0] + "p";
        if (shortName) return p;
        String scene = fw / f[0] + "x" + fh / f[0], frame = fw + "x" + fh;
        return v.equals("original") ? Words.s("game_scene_window_own", "%1$s \u00b7 3D %2$s, frame %3$s (the game's own)", p, scene, frame)
                : Words.s("game_scene_window", "%1$s \u00b7 3D %2$s, frame %3$s", p, scene, frame);
    }
    /** A stored or default Game resolution choice as such a game takes it: one of sceneWindows, else the game's own ("original": a phone size would give a scene below 540p) */
    String sceneChoice(String v) { String[] ws = sceneWindows(); return ws == null || (v != null && java.util.Arrays.asList(ws).contains(v)) ? v : "original"; }
    private int[] sceneFields() {   // {n, own width, own height, largest width, largest height}, or null
        if (!resolution.startsWith("window:")) return null;
        String[] s = resolution.split(":");
        try {
            String[] o = s[2].split("x"), m = s[3].split("x");
            return new int[]{Integer.parseInt(s[1]), Integer.parseInt(o[0]), Integer.parseInt(o[1]), Integer.parseInt(m[0]), Integer.parseInt(m[1])};
        } catch (RuntimeException e) { return null; }
    }

    /**
     * The host's environment lines for a Game resolution choice (Prefs.WINDOWS: "original", "2560x1440", "1920x1080", "1600x900", "1280x720", "960x540", "848x480"): DM_WINDOW_SIZE=&lt;choice&gt; for a game with
     * window_fn rows (its window size) or res_levels rows (a cap on its dynamic resolution); DM_GRAPHICS_SCALE and DM_OPMODE from the choice's graphics_scale row for a game that sizes its scenes by the graphics scale. Such a
     * game has only the few sizes its scales give, so a size choice without a row of its own takes the row of the largest size that fits in it, or the smallest row when none fits (Phone 540p on a game whose
     * smallest is 1280x720); Original without a row sets nothing (the game's own). A row whose scale and mode a larger row also has is a size the scales do not give: it adds
     * DM_GRAPHICS_SIZE=&lt;its size&gt;, which the game's size gate draws (Mario Tennis Fever's 960x540, android/mtf_size.c). None for a game with neither.
     */
    // A graphics_scale row pairs a size with its required mode. Render tables and
    // presets have their own quality, pool and scene constraints.
    boolean autoPanel(boolean manualResolution) {
        return !manualResolution && !renderCfg() && presets.isEmpty()
                && (window.isEmpty() || (displayTiers() && window.equals("original")));
    }

    boolean followsDisplay(boolean manualResolution, int manualMode) {
        return autoPanel(manualResolution) && manualMode < 0 && !profileMode && !resolutionLive();
    }

    static int displayMode(int id, int type, boolean presentation) {
        // A second built-in panel (for example on a Thor) is still handheld.
        if (type == 1) return 0;
        if (type == 2 || type == 3) return 1;   // HDMI or Wi-Fi
        return id != 0 && presentation ? 1 : 0;
    }

    // Largest supported 16:9 size that fits the active display, either orientation.
    // Display-tier games already query the panel directly through VI.
    String displayWindow(int width, int height, String[] choices, String fallback) {
        if (width <= 0 || height <= 0 || !hasResolution() || !window.isEmpty()
                || !presets.isEmpty() || sceneWindows() != null) return fallback;
        if (displayTiers()) return "original";
        int rows = Math.min(Math.min(width, height), Math.max(width, height) * 9 / 16);
        String best = fallback;
        int lines = 0;
        for (String choice : windowChoices(choices)) {
            int[] wh = size(choice);
            if (wh != null && wh[1] <= rows && wh[0] <= Math.max(width, height) && wh[1] > lines) {
                best = choice;
                lines = wh[1];
            }
        }
        return best;
    }

    // A profile with two native sizes already offers the mode directly, unless
    // presets hide those sizes. Window tables select their mode via quality.
    boolean consoleChoice() {
        return !windowTable() && (modes() == null || !presets.isEmpty());
    }

    List<String> resolutionEnv(String choice) { return resolutionEnv(choice, -1); }

    List<String> resolutionEnv(String choice, int mode) {
        List<String> env = new ArrayList<>();
        if (unrealResolution()) {
            String size = windowChoice(choice);
            if (!"original".equals(size)) env.add("DM_UE_RES_" + size.replace('x', 'X') + "=1");
        }
        else if (displayTiers()) {
            String tier = windowChoice(choice);
            if (!"original".equals(tier)) env.add("DM_DISPLAY_RES=" + tier.substring(tier.indexOf('x') + 1));
        }
        else if (resolution.equals("window")) env.add("DM_WINDOW_SIZE=" + choice);
        else if (resolution.startsWith("window:")) env.add("DM_WINDOW_SIZE=" + sceneChoice(choice));   // a choice its list lacks: the game's own
        else {
            int[] m = scaleRow(choice);
            if (m != null) { env.add("DM_GRAPHICS_SCALE=" + m[0]); if (mode < 0) env.add("DM_OPMODE=" + m[1]); }
            int[] g = gateSize(scalePick(choice));
            if (g != null) env.add("DM_GRAPHICS_SIZE=" + g[0] + "x" + g[1]);
        }
        if (mode >= 0) env.add("DM_OPMODE=" + mode);
        return env;
    }

    public static final class Option {
        public final String env;
        public final String label;
        public final String description;
        public final boolean live;   // false = restart, true = live
        public final boolean settingsOnly;   // "settings": a restart option listed only in the launcher's Game options, not in the in-game panel's Next start
        public final String implies; // env var of option implied by this option, or ""
        public final String needs;   // fixup marker required by this option (e.g. "OOT_PATCHES"), or ""

        public Option(String env, String label, String description, boolean live, String implies, String needs) {
            this(env, label, description, live, implies, needs, false);
        }

        public Option(String env, String label, String description, boolean live, String implies, String needs, boolean settingsOnly) {
            this.env = env != null ? env : "";
            this.label = label != null ? label : "";
            this.description = description != null ? description : "";
            this.live = live;
            this.settingsOnly = settingsOnly && !live;
            this.implies = implies != null ? implies : "";
            this.needs = needs != null ? needs : "";
        }

        public Option(String env, String label, String description, boolean live) {
            this(env, label, description, live, "", "");
        }

        public boolean hasImplies() { return !implies.isEmpty(); }
        public boolean hasNeeds() { return !needs.isEmpty(); }

        public String envLine() { return env + "=1"; }

        /** Whether this option's required fixup marker (if any) is present in the pack */
        public boolean isSupported(File packDir) {
            return needs.isEmpty() || hasFixupMarker(packDir, needs);
        }

        @Override public boolean equals(Object o) {
            if (this == o) return true;
            if (!(o instanceof Option)) return false;
            Option that = (Option) o;
            return live == that.live && settingsOnly == that.settingsOnly && env.equals(that.env) && label.equals(that.label)
                    && description.equals(that.description) && implies.equals(that.implies)
                    && needs.equals(that.needs);
        }

        @Override public int hashCode() {
            return java.util.Objects.hash(env, label, description, live, settingsOnly, implies, needs);
        }

        @Override public String toString() {
            return env + "|" + label + "|" + description + "|" + (live ? "live" : settingsOnly ? "settings" : "restart")
                    + (hasImplies() ? "|implies=" + implies : "") + (hasNeeds() ? "|needs=" + needs : "");
        }
    }

    /** Parse option rows encoded as "<env>|<label>|<description>|<restart|live|settings>[|<implies>[|<needs>]]", ';' between them */
    static List<Option> parseOptions(String text) {
        if (text == null || text.trim().isEmpty()) return Collections.emptyList();
        List<Option> out = new ArrayList<>();
        for (String row : text.split(";")) {
            String r = row.trim();
            if (r.isEmpty()) continue;
            String[] f = r.split("\\|", -1);
            if (f.length >= 3 && !f[0].trim().isEmpty()) {
                boolean live = f.length > 3 && "live".equalsIgnoreCase(f[3].trim());
                boolean settingsOnly = f.length > 3 && "settings".equalsIgnoreCase(f[3].trim());
                String implies = f.length > 4 ? f[4].trim() : "";
                String needs = f.length > 5 ? f[5].trim() : "";
                out.add(new Option(f[0].trim(), f[1].trim(), f[2].trim(), live, implies, needs, settingsOnly));
            }
        }
        return Collections.unmodifiableList(out);
    }

    /** Find an enabled option that implies targetOpt, or null */
    static Option findImpliedBy(List<Option> options, Option targetOpt, java.util.function.Predicate<String> isOptionOn) {
        if (options == null || targetOpt == null) return null;
        for (Option opt : options) {
            if (opt != targetOpt && !opt.implies.isEmpty() && opt.implies.equals(targetOpt.env) && isOptionOn.test(opt.env)) {
                return opt;
            }
        }
        return null;
    }

    /** Build environment lines ("<ENV>=1") for enabled options */
    static List<String> buildOptionsEnv(List<Option> options, java.util.function.Predicate<String> isOptionOn) {
        List<String> env = new ArrayList<>();
        if (options == null || options.isEmpty()) return env;
        for (Option opt : options) {
            boolean on = isOptionOn.test(opt.env) || findImpliedBy(options, opt, isOptionOn) != null;
            if (on) env.add(opt.envLine());
        }
        return env;
    }

    /** A recommendation can apply before the pack has been rebuilt with the required hook. */
    List<String> optionsEnv(File packDir, java.util.function.Predicate<String> isOptionOn) {
        List<Option> supported = new ArrayList<>();
        for (Option opt : options) if (opt.isSupported(packDir)) supported.add(opt);
        return buildOptionsEnv(supported, isOptionOn);
    }

    /** hasFixupMarker for a line of the file's header (its first lines, all starting with #): stops at the first other line, so a miss does not read the whole table */
    static boolean fixupHeader(File packDir, String marker) {
        File f = packDir == null ? null : new File(packDir, "main.fixups.tsv");
        if (f == null || !f.isFile()) return false;
        try (BufferedReader r = Files.newBufferedReader(f.toPath(), StandardCharsets.UTF_8)) {
            for (String line; (line = r.readLine()) != null && line.startsWith("#"); ) if (line.equals("# " + marker + "\t1")) return true;
        } catch (IOException e) { /* no answer: not there */ }
        return false;
    }

    /** Whether a pack's main.fixups.tsv has "# <marker> 1" */
    static boolean hasFixupMarker(File packDir, String marker) {
        if (packDir == null || !packDir.isDirectory() || marker == null || marker.trim().isEmpty()) return false;
        File f = new File(packDir, "main.fixups.tsv");
        if (!f.isFile()) return false;
        String target = "# " + marker.trim();
        try (BufferedReader r = Files.newBufferedReader(f.toPath(), StandardCharsets.UTF_8)) {
            String line;
            while ((line = r.readLine()) != null && line.startsWith("#")) {
                if (line.startsWith(target)) {
                    String[] parts = line.split("\\s+");
                    if (parts.length >= 3 && marker.trim().equals(parts[1]) && "1".equals(parts[2])) return true;
                }
            }
        } catch (IOException e) {
            return false;
        }
        return false;
    }


    /**
     * Whether Game resolution changes while the game runs (the in-game panel): only for a game with graphics_scale rows, whose host changes the graphics scale and operation mode
     * live and posts the console's notifications (Native.graphicsSet). A window_fn game's window size is written into its code at load, and a res_levels game's level lists
     * are rewritten in its read-only data at load (loader.c): both apply at the next start.
     */
    boolean resolutionLive() { return resolution.startsWith("scale:"); }

    /**
     * The graphics scale, operation mode and graphics size for a choice while the game runs (Native.graphicsSet): {scale, mode, width, height} of the row resolutionEnv takes, the size
     * 0x0 unless the row has DM_GRAPHICS_SIZE; {-1, -1, 0, 0} where it sets nothing (Original without a row: the game's own, as a start without the lines); null for a game without
     * graphics_scale rows.
     */
    int[] resolutionLive(String choice) {
        if (!resolutionLive()) return null;
        int[] m = scaleRow(choice), g = gateSize(scalePick(choice));
        return m == null ? new int[] {-1, -1, 0, 0} : new int[] {m[0], m[1], g != null ? g[0] : 0, g != null ? g[1] : 0};
    }

    /**
     * A graphics_scale row's size when the scales do not give it: another row has the same scale and mode and is larger on both sides (Mario Tennis Fever's 960x540 beside its
     * 1280x720, both handheld scale 2), so the host's size gate for that game draws it (DM_GRAPHICS_SIZE); null for any other row
     */
    private int[] gateSize(String row) {
        if (row == null || !resolution.startsWith("scale:")) return null;
        int eq = row.indexOf('=');
        int[] s = size(row.substring(0, eq));
        if (s == null) return null;
        for (String r : resolution.substring(6).split(",")) {
            int e = r.indexOf('=');
            if (e <= 0 || r.equals(row) || !r.substring(e).equals(row.substring(eq))) continue;
            int[] o = size(r.substring(0, e));
            if (o != null && o[0] > s[0] && o[1] > s[1]) return s;
        }
        return null;
    }

    /** The choice's graphics_scale row as {scale, operation mode (0 handheld, 1 console)}: its own row, else the largest that fits in it, else the smallest; null when none applies */
    private int[] scaleRow(String choice) {
        String r = scalePick(choice);
        if (r == null) return null;
        int eq = r.indexOf('='), sl = r.indexOf('/');
        try { return new int[] {Integer.parseInt(r.substring(eq + 1, sl)), r.substring(sl + 1).equals("handheld") ? 0 : 1}; } catch (NumberFormatException e) { return null; }
    }

    /**
     * A choice's label for this game: the selected row's override, or Prefs' name with a size hint when the choice falls back to another row.
     */
    String windowLabel(String choice, String name) {
        String[] row = windowChoiceRow(choice);
        if (row != null) return row[0].equals("original") ? Words.s("game_res_up_to_own", "Up to %1$s (dynamic, the game's own)", row[1])
                : Words.s("game_res_up_to", "Up to %1$s (dynamic)", row[1]);
        String r = scalePick(choice);
        if (r == null) return name;
        String c = r.substring(0, r.indexOf('='));
        for (String label : scaleLabels.split(",")) {
            if (!label.startsWith(c + "=")) continue;
            String value = label.substring(c.length() + 1);
            String mode = modeName(r.endsWith("/console") ? 0 : 1);
            if (value.equals("mode")) return mode;
            int[] dimensions = size(value);
            if (dimensions != null) return mode + " (" + dimensions[1] + "p)";
        }
        if (c.equals(choice)) return name;
        return size(c) == null ? name : Words.s("game_res_draws_here", "%1$s \u00b7 draws %2$s here", name, c);
    }

    /**
     * The Game resolution choices this game offers, in the lists' order: its res_choice rows' (a res_levels game, whose cap only lowers the game's own level lists, so that
     * several sizes give one result), else all of the launcher's (all)
     */
    String[] windowChoices(String[] all) {
        if (unrealResolution()) return ("original," + resolution.substring(3)).split(",");
        if (displayTiers()) return new String[]{"original", "2560x1440", "1920x1080", "1280x720"};
        if (windowChoices.isEmpty()) return all;
        List<String> out = new ArrayList<>();
        for (String r : windowChoices.split(",")) { int eq = r.indexOf('='); if (eq > 0) out.add(r.substring(0, eq)); }
        return out.isEmpty() ? all : out.toArray(new String[0]);
    }

    /** The offered choice a stored Game resolution value gives (a res_choice row that names it as giving the same), else the value itself */
    String windowChoice(String v) {
        if (unrealResolution()) {
            // The global 480p preset is 848 pixels wide. Unreal rounds the scene width independently.
            if (v == null || !v.matches("[0-9]+x[0-9]+")) return "original";
            String height = v.substring(v.indexOf('x'));
            for (String size : resolution.substring(3).split(",")) if (size.endsWith(height)) return size;
            return "original";
        }
        if (displayTiers()) {
            if ("2560x1440".equals(v) || "1920x1080".equals(v)) return v;
            if ("1280x720".equals(v) || "1600x900".equals(v) || "960x540".equals(v) || "848x480".equals(v)) return "1280x720";
            return "original";
        }
        String[] row = windowChoiceRow(v);
        return row == null ? v : row[0];
    }

    /** {choice, largest size} of the res_choice row that offers v or names it as giving the same; null without one */
    private String[] windowChoiceRow(String v) {
        if (v == null || windowChoices.isEmpty()) return null;
        for (String r : windowChoices.split(",")) {
            int eq = r.indexOf('=');
            if (eq <= 0) continue;
            String[] f = r.substring(eq + 1).split("\\|");
            if (r.substring(0, eq).equals(v) || java.util.Arrays.asList(f).subList(1, f.length).contains(v)) return new String[] {r.substring(0, eq), f[0]};
        }
        return null;
    }

    static String modeName(int k) { return k == 0 ? Words.s("game_docked", "Docked") : Words.s("game_handheld", "Handheld"); }

    /**
     * The two-choice form of Game resolution: a game whose graphics_scale rows are one console row and one handheld row, both sizes (the game's docked and handheld
     * outputs, nothing between them), gets the choices Docked and Handheld instead of the phone sizes (Game settings, the in-game panel). {the console row's size,
     * the handheld row's size}: the values the two choices store. Null for any other game
     */
    String[] modes() {
        if (!resolution.startsWith("scale:")) return null;
        String[] rs = resolution.substring(6).split(",");
        if (rs.length != 2) return null;
        String[] m = new String[2];
        for (String r : rs) {
            int eq = r.indexOf('='), sl = r.indexOf('/');
            if (eq <= 0 || sl < eq || size(r.substring(0, eq)) == null) return null;
            String mode = r.substring(sl + 1);
            int k = mode.equals("console") ? 0 : mode.equals("handheld") ? 1 : -1;
            if (k < 0 || m[k] != null) return null;
            m[k] = r.substring(0, eq);
        }
        return m;
    }

    /** A two-choice form's label (k: 0 docked, 1 handheld): "Docked (1152p)" for a console row of 2048x1152, "Handheld (1080p)" for a handheld row of 1920x1080; null without the form */
    String modeLabel(int k) {
        String[] m = modes();
        return m == null ? null : windowLabel(m[k], modeName(k) + " (" + size(m[k])[1] + "p)");
    }

    /**
     * Which of the two choices a Game resolution value takes (the row resolutionEnv takes): 0 docked, 1 handheld; -1 without the form. Original takes no row and starts the
     * game as its profile's op_mode says; it shows as Docked (an older choice, or Settings' default), and picking Docked stores the console row's size
     */
    int modeOf(String choice) {
        String[] m = modes();
        if (m == null) return -1;
        String r = scalePick(choice);
        if (r == null) return choice.equals("original") ? 0 : -1;
        String c = r.substring(0, r.indexOf('='));
        return c.equals(m[0]) ? 0 : c.equals(m[1]) ? 1 : -1;
    }

    /**
     * The window a Game resolution value gives this game, as a comparable choice (ResPresets.current): the choice of the graphics_scale row it takes (Phone 540p → "1280x720"
     * on a game whose smallest row is 1280x720), null where it takes none; the value itself for a game without graphics_scale rows
     */
    String windowRow(String choice) {
        if (choice == null || !resolution.startsWith("scale:")) return choice;
        String r = scalePick(choice);
        return r == null ? null : r.substring(0, r.indexOf('='));
    }

    /** The graphics_scale row a choice takes ("WxH=scale/mode"): its own, else the largest that fits in it, else the smallest; null without rows */
    private String scalePick(String choice) {
        if (!resolution.startsWith("scale:")) return null;
        String hit = null, fit = null, least = null;
        long fitPx = -1, leastPx = Long.MAX_VALUE;
        int[] want = size(choice);
        for (String r : resolution.substring(6).split(",")) {
            int eq = r.indexOf('='), sl = r.indexOf('/');
            if (eq <= 0 || sl < eq) continue;
            String c = r.substring(0, eq);
            if (c.equals(choice)) { hit = r; break; }
            int[] s = size(c);
            if (s == null || want == null) continue;
            long px = (long) s[0] * s[1];
            if (s[0] <= want[0] && s[1] <= want[1] && px > fitPx) { fit = r; fitPx = px; }
            if (px < leastPx) { least = r; leastPx = px; }
        }
        return hit != null ? hit : fit != null ? fit : least;
    }

    /** "WxH" as {w, h}; null for "original" or anything else */
    private static int[] size(String c) {
        int x = c.indexOf('x');
        if (x <= 0) return null;
        try { return new int[] {Integer.parseInt(c.substring(0, x)), Integer.parseInt(c.substring(x + 1))}; } catch (NumberFormatException e) { return null; }
    }

    // ---- Resolution, Upscaling quality and Graphics quality: a game whose profile has a render_cfg row (the host writes its output and render size into the game's render
    // configurations, hle_render.c; build.gradle resolutionOf: "render:<min output height>:<original WxH>:<render_cfg max_render WxH>:<the game's own pool MiB>:<MiB=WxH>/…:<out_h>",
    // the last three from its rt_pool row, empty without one). Three rows in Game settings and the in-game panel instead of Game resolution ----

    /** The launcher's sizes (Prefs.WINDOWS without Original and Phone 900p, here because the JVM test has no Prefs), largest first: a render_cfg game's Resolution rows */
    static final String[] SIZES = {"2560x1440", "1920x1080", "1280x720", "960x540", "848x480"};
    /** The upscaling choices, best first: the render size in percent of the output (DM_RENDER_PCT); 100 is the output itself (the upscaler only anti-aliases) */
    static final int[] RENDER_PCTS = {100, 67, 59, 50, 33};
    static final int RENDER_PCT_DEFAULT = 50;

    /** A render setting: the output (a size of SIZES or "original"), the render scale in percent and the graphics quality (true quality, false performance) */
    static final class Render {
        final String out; final int pct; final boolean quality;
        Render(String out, int pct, boolean quality) { this.out = out; this.pct = pct; this.quality = quality; }
        @Override public boolean equals(Object o) { return o instanceof Render && ((Render) o).out.equals(out) && ((Render) o).pct == pct && ((Render) o).quality == quality; }
        @Override public int hashCode() { return out.hashCode() * 31 + pct * 2 + (quality ? 1 : 0); }
        @Override public String toString() { return out + "@" + pct + (quality ? "/quality" : "/performance"); }
    }

    /** Whether the profile has a render_cfg row: the three rows are shown only then */
    boolean renderCfg() { return resolution.startsWith("render:"); }
    /**
     * Whether the rows come from a window_table row (build.gradle windowTableOf; the host's loader.c window_table_apply): start-only, so the in-game panel does not show them; no
     * render lever, so Upscaling quality is not shown; the Resolution list adds the game's largest window (the row's top entry)
     */
    boolean windowTable() { return renderCfg() && renderField(7).equals("wt"); }
    private String renderField(int i) { String[] f = resolution.split(":", -1); return f.length > i ? f[i] : ""; }
    private int renderMin() { try { return Integer.parseInt(renderField(1)); } catch (NumberFormatException e) { return 720; } }
    private int[] renderOriginal() { int[] s = size(renderField(2)); return s != null ? s : new int[] {1920, 1080}; }
    private int[] renderCap() { int[] s = size(renderField(3)); return s != null ? s : new int[] {1280, 720}; }
    private String[] renderTiers() { return renderField(5).isEmpty() ? new String[0] : renderField(5).split("/"); }

    /** The Resolution choices, largest first: the launcher's sizes from the row's smallest output height up, and Original (the row's original size) in its place */
    String[] renderOutputs() {
        int oh = renderOriginal()[1];
        List<String> l = new ArrayList<>();
        boolean orig = false;
        List<String> sizes = new ArrayList<>(java.util.Arrays.asList(SIZES));
        if (windowTable()) { int[] t = renderCap(); String top = t[0] + "x" + t[1]; if (!sizes.contains(top) && t[1] > size(sizes.get(0))[1]) sizes.add(0, top); }
        for (String w : sizes) {
            int[] s = size(w);
            if (s[1] < renderMin()) continue;
            if (!orig && s[1] <= oh) { l.add("original"); orig = true; }
            if (s[1] != oh) l.add(w);
        }
        if (!orig) l.add("original");
        return l.toArray(new String[0]);
    }
    /** An output choice's size: Original is the row's original */
    int[] renderOut(String out) { return out.equals("original") ? renderOriginal() : size(out); }

    /**
     * A Resolution choice's label: "<height>p" from heightFmt ("%dp"), Original from originalFmt with its height ("%dp (original docked)"), and heavyFmt around a size above the
     * original ("%s (heavy)"). The formats are the app's string resources (render_res_height, render_res_original, render_heavy)
     */
    String renderOutLabel(String out, String heightFmt, String originalFmt, String heavyFmt) {
        if (out.equals("original")) return String.format(Locale.ROOT, originalFmt, renderOriginal()[1]);
        int[] s = size(out);
        String l = String.format(Locale.ROOT, heightFmt, s[1]);
        return s[1] > renderOriginal()[1] ? String.format(Locale.ROOT, heavyFmt, l) : l;
    }
    /** An Upscaling quality choice's label: names[i] for RENDER_PCTS[i] (render_upscale), heavyFmt around 100 % */
    static String renderPctLabel(int pct, String[] names, String heavyFmt) {
        for (int i = 0; i < RENDER_PCTS.length; i++) if (RENDER_PCTS[i] == pct) return pct == 100 ? String.format(Locale.ROOT, heavyFmt, names[i]) : names[i];
        return pct + " %";
    }

    /**
     * The setting stored for this game, read the way the launcher shows it (a lazy migration: nothing is rewritten until the player picks): window = Prefs.gameWindow (the old Game
     * resolution value), pct and quality -1 when not stored. An old 2048x1152 or Original (the old Docked) gives Original with Performance upscaling (50 %) and Quality graphics;
     * a size below the smallest offered (540p, 480p) gives the smallest (720p); a size not offered, or none, gives the profile's default (android_window, else 1080p); unset pct 50,
     * unset quality Performance
     */
    Render renderSetting(String window, int pct, int quality) {
        if (wtQuality()) { Render d = wtDefault(); return wtNormal(window == null || window.isEmpty() ? d.out : window, pct < 0 ? d.pct : pct, quality != 0); }   // (quality rows: wtNormal; unset: wtDefault)
        List<String> outs = java.util.Arrays.asList(renderOutputs());
        String o = window == null ? "" : window;
        int[] orig = renderOriginal(), s = size(o);
        boolean docked = o.equals("original") || (s != null && s[0] == orig[0] && s[1] == orig[1]);
        if (docked) o = "original";
        else if (s != null && s[1] < renderMin()) o = outs.get(outs.size() - 1);
        else if (!outs.contains(o)) o = outs.contains(this.window) ? this.window : "1920x1080";
        int p = RENDER_PCT_DEFAULT;
        for (int k : RENDER_PCTS) if (k == pct) p = pct;
        boolean q = quality < 0 ? (docked || (windowTable() && o.equals("original"))) && pct < 0 : quality == 1;   // (a window_table game without a stored value: Original, Quality, as the game starts)
        return new Render(o, p, q);
    }

    /**
     * A window_table game's display line (loader.c window_table_apply): the display's 16:9 area, landscape, the width rounded down to a multiple of 32 and at most the row's top
     * entry, the height width * 9 / 16 (3392x1908 on a 3392x2400 panel). Null when the display is too small for a 16:9 area of 640x360
     */
    String windowDisplay(int w, int h) {
        int lw = Math.max(w, h), lh = Math.min(w, h), t = renderCap()[0];
        long fit = Math.min((long) lw, (long) lh * 16 / 9);
        int dw = (int) Math.min(fit, t) / 32 * 32;
        return dw < 640 ? null : "DM_WINDOW_DISPLAY=" + dw + "x" + dw * 9 / 16;
    }

    // ---- A window_table game with quality rows (build.gradle windowTableOf: "…:wt:<res heights>:<idx=num/den[@slot],…>:<handheld own WxH>:<handheld crop WxH>:<d>:<DLSS lower div>
    // [:<slot=idx,…[%pct]>;…]"; the host's window_table.h wtab_*, whose checks these mirror one for one; LauncherJvmTest.wtQuality and t_window_table.c hold the same
    // vectors). Resolution = the DLSS output T is the primary row. Upscaling quality is a slot (WT_SLOTS: the render in percent of T, one per render_upscale entry: Native 100,
    // Quality 75, Balanced 67, Performance 50, Ultra performance 40), offered where the slot's quality row or one of its render-factor candidates is valid for T (wtPick);
    // Graphics quality Performance = handheld, whose own ratio fixes the Upscaling quality. The quality is stored as its slot; a stored render_cfg percentage reads as a slot
    // (wtSlotIndex: 59 as 67, 33 as 40) and is rewritten only when the player picks ----

    /** Whether the window_table row has quality rows */
    boolean wtQuality() { return windowTable() && !renderField(8).isEmpty(); }
    private int display16x9H;   // the display's 16:9 height (windowDisplay's), 0 unknown: no display-matched Resolution
    /** Sets the display the lists are made for (the launcher's window; the host takes the same from DM_WINDOW_DISPLAY) */
    void wtDisplay(int w, int h) { String d = windowDisplay(w, h); display16x9H = d == null ? 0 : Integer.parseInt(d.substring(d.indexOf('x') + 1)); }
    /** The Upscaling quality slots, best first: the render in percent of T, one per R.array.render_upscale entry */
    static final int[] WT_SLOTS = {100, 75, 67, 50, 40};
    /** The slot of Resolution Original (the game's own sizes and its own docked index 7, the Balanced row) */
    static final int WT_ORIGINAL = 67;
    /** The slots the Upscaling quality rows list (Game settings, the in-game panel) */
    int[] wtSlots() { return WT_SLOTS.clone(); }
    /** A stored quality's slot position, -1 none: 59 (render_cfg's Balanced, no slot here) reads as 67, 33 (render_cfg's Ultra performance) as 40 */
    static int wtSlotIndex(int pct) {
        int p = pct == 59 ? 67 : pct == 33 ? 40 : pct;
        for (int i = 0; i < WT_SLOTS.length; i++) if (WT_SLOTS[i] == p) return i;
        return -1;
    }
    private boolean devFsr3 = true;   // the Upscaler filter (wtDevice); unset: every row
    /**
     * Sets the Upscaler the lists are made for (Prefs.render): a render-factor row above 67 % (Native, Quality) is offered only with FSR 3.1 as the Upscaler, on every device
     * whatever its RAM. These rows give the temporal upscaler more input pixels to reduce FSR 3.1's shimmer and ghosting at thin moving edges, and they were checked on a
     * device with FSR 3.1 only; with the other upscalers they are not tested, so they are not offered there. Balanced and below are offered with every upscaler
     */
    void wtDevice(boolean fsr3) { devFsr3 = fsr3; }
    /** The quality rows: {docked index, num, den, slot (0 none)} */
    private int[][] wtQs() {
        String[] f = renderField(9).split(",");
        int[][] q = new int[f.length][];
        for (int i = 0; i < f.length; i++) {
            String s = f[i]; int e = s.indexOf('='), d = s.indexOf('/'), a = s.indexOf('@');
            q[i] = new int[] {Integer.parseInt(s.substring(0, e)), Integer.parseInt(s.substring(e + 1, d)), Integer.parseInt(s.substring(d + 1, a < 0 ? s.length() : a)),
                              a < 0 ? 0 : Integer.parseInt(s.substring(a + 1))};
        }
        return q;
    }
    /** The render-factor slots: {slot, pct, docked index…} (game.tsv r<slot>=<idx>,…[%<pct>]) */
    private int[][] wtFrs() {
        String f = renderField(14);
        if (f.isEmpty()) return new int[0][];
        String[] t = f.split(";"); int[][] r = new int[t.length][];
        for (int i = 0; i < t.length; i++) {
            int e = t[i].indexOf('='), pc = t[i].indexOf('%'), slot = Integer.parseInt(t[i].substring(0, e));
            String[] ix = t[i].substring(e + 1, pc < 0 ? t[i].length() : pc).split(",");
            r[i] = new int[2 + ix.length]; r[i][0] = slot; r[i][1] = pc < 0 ? slot : Integer.parseInt(t[i].substring(pc + 1));
            for (int j = 0; j < ix.length; j++) r[i][2 + j] = Integer.parseInt(ix[j]);
        }
        return r;
    }
    private int wtLowerDiv() { try { return Integer.parseInt(renderField(13)); } catch (NumberFormatException e) { return 0; } }
    /** The row position of the handheld family's ratio (the handheld own DLSS output over its crop entry), -1 none */
    private int wtHandheld() {
        int[] o = size(renderField(10)), c = size(renderField(11)); int[][] q = wtQs();
        for (int i = 0; o != null && c != null && i < q.length; i++) if ((long) o[0] * q[i][2] == (long) c[0] * q[i][1] && (long) o[1] * q[i][2] == (long) c[1] * q[i][1]) return i;
        return -1;
    }
    /** T's width for a height: 16:9 with even sides from 640x360, else 0 (window_table.h wtab_tw) */
    static int wtTw(int th) { return th >= 360 && th % 9 == 0 && th % 2 == 0 && (th * 16 / 9) % 2 == 0 ? th * 16 / 9 : 0; }
    /** The Resolution heights: the row's, and the display-matched one (half the display's 16:9 height) when it is a T, ascending */
    int[] wtHeights() {
        java.util.TreeSet<Integer> s = new java.util.TreeSet<>();
        for (String h : renderField(8).split("/")) s.add(Integer.parseInt(h));
        if (renderField(12).equals("d") && display16x9H % 2 == 0 && wtTw(display16x9H / 2) > 0) s.add(display16x9H / 2);
        int[] a = new int[s.size()]; int i = 0; for (int h : s) a[i++] = h; return a;
    }
    /** The crop {w, h} for T (height th) with row position qi, console or handheld, null when any check fails (window_table.h wtab_sr_crop) */
    int[] wtCrop(int th, int qi, boolean console) {
        int[][] q = wtQs();
        if (qi < 0 || qi >= q.length) return null;
        return wtIdxCrop(th, q[qi][0], q[qi][1], q[qi][2], console);
    }
    /**
     * The crop {w, h} for T (height th) with docked index idx at ratio num / den, null when any check fails (window_table.h wtab_idx_crop): whole, at most the top entry, even
     * sides, the render cut (crop / 3 above 640x360), the game's ceil gives T back, the NDSR rule (index 7 an exact half, else T below the crop), docked the DLSS range at DRS
     * levels 0..4
     */
    private int[] wtIdxCrop(int th, int idx, int num, int den, boolean console) {
        int tw = wtTw(th); int[] top = renderCap();
        if (tw == 0 || num <= 0 || den <= 0) return null;
        if (((long) tw * den) % num != 0 || ((long) th * den) % num != 0) return null;
        int w = (int) ((long) tw * den / num), h = (int) ((long) th * den / num);
        if (w > top[0] || h > top[1]) return null;
        if (w % 2 != 0 || h % 2 != 0) return null;   // even crop sides (wtab_sr_crop WTAB_SR_ODD)
        if (w / 3 <= 640 || h / 3 <= 360) return null;
        if (((long) w * num + den - 1) / den != tw || ((long) h * num + den - 1) / den != th) return null;
        if (console && idx == 7 ? (tw * 2 != w || th * 2 != h) : (tw >= w || th >= h)) return null;
        int ld = wtLowerDiv();
        if (console && ld > 0) for (int l = 0; l < 5; l++) {
            int rw = levelRender(w, l), rh = levelRender(h, l);
            if (rw < (tw + ld - 1) / ld || rh < (th + ld - 1) / ld || rw > tw || rh > th) return null;
        }
        return new int[] {w, h};
    }
    /** The game's docked render at DRS level 0..4 (docked_sr.h dsr_level_render) */
    private static int levelRender(int crop, int level) {
        double[] f = {1.3333333730697632, 1.2666666507720947, 1.1666666269302368, 1.0666667222976685, 1.0};
        return (int) (crop * (1.0 / 3.0) * 0.75 * f[level] + 0.5);
    }

    // The render factor (docked_sr.h dsr_factor_pick, game.py wt_factor_pick: the same arithmetic in all three, every product its own statement in double or float as written)
    /** The game's NDSR ratio by docked index (docked_sr.h dsr_num / dsr_den) */
    static final int[] WT_NUM = {10, 8, 8, 8, 6, 7, 6, 6, 5, 4}, WT_DEN = {12, 10, 11, 12, 10, 12, 11, 12, 11, 12};
    private static final double[] WT_LF = {1.3333333730697632, 1.2666666507720947, 1.1666666269302368, 1.0666667222976685, 1.0};
    private static long c4(long n) { return n >= 0 ? (n + 3) / 4 * 4 : -((-n) / 4 * 4); }
    /** {smallest, largest} render side for crop side c at factor f, DRS level lv, over the 9 models (trunc, round, ceil, then up to a multiple of 4; double and two float orders) */
    static long[] wtLevelSizes(int c, float f, int lv) {
        double F = WT_LF[lv];
        double a = (double) c * (double) f; a = a * 0.75; double x0 = a * F;
        float b = (float) ((double) c * (double) f); b = (float) ((double) b * 0.75); double x1 = (double) (float) ((double) b * F);
        float k = (float) ((double) f * 0.75); k = (float) ((double) k * F); double x2 = (double) (float) ((double) c * (double) k);
        double[] x = {x0, x1, x2}; long lo = 0, hi = 0;
        for (int i = 0; i < 3; i++) {
            long[] g = {(long) Math.floor(x[i]), (long) Math.floor(x[i] + 0.5), (long) Math.ceil(x[i])};
            for (int j = 0; j < 3; j++) { long v = c4(g[j]); if (i == 0 && j == 0) lo = hi = v; if (v < lo) lo = v; if (v > hi) hi = v; }
        }
        return new long[] {lo, hi};
    }
    /**
     * The factor for a crop cw x ch and T tw x th at pct % (docked_sr.h dsr_factor_pick): the largest W (a multiple of 4, at most T x pct / 100) with a level-0 size every
     * model gives, the factor centred in its band, the best margin first; every level inside the DLSS range [ceil(T / ld), T]. {f bits, W, H}, null when none
     */
    static int[] wtFactor(int cw, int ch, int tw, int th, int pct, int ld) {
        if (cw <= 0 || ch <= 0 || tw <= 0 || th <= 0 || pct <= 0 || pct > 100) return null;
        double k0 = (double) cw * 0.75; k0 = k0 * WT_LF[0];
        double asp = (double) ch / (double) cw;
        long lw = ld > 0 ? (tw + ld - 1) / ld : 0, lh = ld > 0 ? (th + ld - 1) / ld : 0;
        for (double m : new double[] {1.0, 0.5, 0.25}) {
            long w0 = 4 * (((long) tw * pct) / 400);
            for (long W = w0; W > w0 - 20; W -= 4) {
                double wlo = (double) W - 3.0; wlo = wlo + m; double whi = (double) W - m;
                double t = whi * asp; t = t + 3.0;
                long hs = 4 * (long) (th / 4), hc = c4((long) Math.ceil(t));
                if (hc < hs) hs = hc;
                double u = wlo * asp; long hstop = (long) u - 4;
                double lo = 0, hi = 0; long hf = -1;
                for (long H = hs; H > hstop; H -= 4) {
                    double a = (double) H - 3.0; a = a + m; a = a / asp; double b = (double) H - m; b = b / asp;
                    lo = wlo > a ? wlo : a; hi = whi < b ? whi : b;
                    if (lo <= hi) { hf = H; break; }
                }
                if (hf < 0) continue;
                double mid = lo + hi; mid = mid / 2; mid = mid / k0;
                float f = (float) mid;
                long[] a0 = wtLevelSizes(cw, f, 0), b0 = wtLevelSizes(ch, f, 0);
                if (a0[0] != W || a0[1] != W || b0[0] != hf || b0[1] != hf) continue;
                boolean ok = true;
                for (int l = 0; l < 5 && ok; l++) { long[] a = wtLevelSizes(cw, f, l), b = wtLevelSizes(ch, f, l); if (a[1] > tw || b[1] > th || a[0] < lw || b[0] < lh) ok = false; }
                if (ok) return new int[] {Float.floatToRawIntBits(f), (int) W, (int) hf};
            }
        }
        return null;
    }
    /**
     * A render-factor candidate at T, console (window_table.h wtab_factor_crop): pct 51..100, the index's crop (T / its ratio) valid at the game's own factor (the refused
     * factor's fallback) and not the top entry, and a factor pick. {cw, ch, f bits, W, H of level 0}, null when not
     */
    int[] wtFactorCrop(int idx, int pct, int th) {
        if (pct < 51 || pct > 100 || idx < 0 || idx >= WT_NUM.length) return null;
        int[] c = wtIdxCrop(th, idx, WT_NUM[idx], WT_DEN[idx], true), top = renderCap();
        if (c == null || c[0] >= top[0] || c[1] >= top[1]) return null;
        int[] f = wtFactor(c[0], c[1], wtTw(th), th, pct, wtLowerDiv());
        return f == null ? null : new int[] {c[0], c[1], f[0], f[1], f[2]};
    }
    /**
     * The pick for a slot at T, console (window_table.h wtab_slot_pick, the same order): 1. the slot's own quality row unless its crop is the top entry; 2. the
     * slot's render-factor candidates in order (one above 67 % only where the device filter, wtDevice, allows it); 3. the own row at the top crop. {docked index, crop w, crop h,
     * pct (0: the own row at the game's factor), f bits, level 0 W, H}, null when the slot has nothing valid at T
     */
    int[] wtPick(int th, int slot) {
        int[][] q = wtQs(); int[] top = renderCap(), own = null; int oi = -1;
        for (int i = 0; i < q.length; i++) if (q[i][3] == slot) { oi = i; break; }
        if (oi >= 0) own = wtCrop(th, oi, true);
        if (own != null && own[0] < top[0] && own[1] < top[1]) return new int[] {q[oi][0], own[0], own[1], 0, 0, 0, 0};
        for (int[] r : wtFrs()) if (r[0] == slot) for (int j = 2; j < r.length; j++) {
            int[] c = wtFactorCrop(r[j], r[1], th);
            if (c == null || (r[1] > 67 && !devFsr3)) continue;
            return new int[] {r[j], c[0], c[1], r[1], c[2], c[3], c[4]};
        }
        return own != null ? new int[] {q[oi][0], own[0], own[1], 0, 0, 0, 0} : null;
    }
    /** The Upscaling quality choices valid for T at height th (console), as slots, best first; the handheld family's only one in handheld */
    int[] wtPcts(int th, boolean console) {
        List<Integer> l = new ArrayList<>();
        if (!console) { int h = wtHandheld(); if (h >= 0 && wtSlotIndex(wtQs()[h][3]) >= 0) l.add(wtQs()[h][3]); }
        else for (int s : WT_SLOTS) if (wtPick(th, s) != null) l.add(s);
        int[] a = new int[l.size()]; for (int i = 0; i < a.length; i++) a[i] = l.get(i); return a;
    }
    private int wtOwnH(boolean console) { return console ? renderOriginal()[1] : size(renderField(10))[1]; }
    /** The Resolution choices of a family, largest first: every height with a valid quality (handheld: valid at its own ratio), Original before the first height at or below the family's own */
    String[] wtOutputs(boolean console) {
        int[] hs = wtHeights(); List<String> l = new ArrayList<>(); boolean orig = false; int oh = wtOwnH(console);
        for (int i = hs.length - 1; i >= 0; i--) {
            if (wtPcts(hs[i], console).length == 0 || (!console && wtCrop(hs[i], wtHandheld(), false) == null)) continue;
            if (!orig && hs[i] <= oh) { l.add("original"); orig = true; }
            l.add(wtTw(hs[i]) + "x" + hs[i]);
        }
        if (!orig) l.add("original");
        return l.toArray(new String[0]);
    }
    /**
     * A stored setting made valid (the read path, so a stale pair never reaches the start): an unknown Resolution takes the nearest lower one of the family's list (the
     * lowest when none is lower; Original counts as the family's own height); then the quality: Original keeps the game's own (WT_ORIGINAL); else the stored quality when
     * valid for T, otherwise the nearest valid slot, the higher quality first (a hidden Native or Quality reads as Balanced where that is valid). Handheld keeps the stored
     * quality as its slot (Graphics quality Quality brings it back) but uses its own
     */
    Render wtNormal(String out, int pct, boolean console) {
        List<String> outs = java.util.Arrays.asList(wtOutputs(console));
        String o = out;
        if (!outs.contains(o)) {
            int[] s = size(o); int want = s == null ? wtOwnH(console) : s[1];
            String best = null; int bh = -1, low = Integer.MAX_VALUE; String lowest = null;
            for (String c : outs) { int h = c.equals("original") ? wtOwnH(console) : size(c)[1]; if (h <= want && h > bh) { bh = h; best = c; } if (h < low) { low = h; lowest = c; } }
            o = best != null ? best : lowest;
        }
        int p = pct;
        if (console) {
            int[] ok = o.equals("original") ? new int[] {WT_ORIGINAL} : wtPcts(size(o)[1], true);
            int pos = wtSlotIndex(pct); boolean in = false; for (int k : ok) in |= k == pct;
            if (!in) {
                p = ok.length > 0 ? ok[0] : WT_ORIGINAL;
                int from = pos < 0 ? wtSlotIndex(WT_ORIGINAL) : pos;
                search:
                for (int d = 0; d < WT_SLOTS.length; d++) for (int sgn : new int[] {-1, 1}) { int at = from + sgn * d; for (int k : ok) if (at >= 0 && wtSlotIndex(k) == at) { p = k; break search; } }
            }
        } else { int i = wtSlotIndex(p); p = i < 0 ? WT_ORIGINAL : WT_SLOTS[i]; }
        return new Render(o, p, console);
    }
    /** The one-time reset of an older stored setting (a Game resolution value stored before the quality rows): Original, the game's own quality, Quality, the game's own start */
    Render wtReset() { return new Render("original", WT_ORIGINAL, true); }
    /**
     * The default when the game has no Resolution and no Upscaling quality of its own (a fresh install, or both unset): 1080p, Performance, Quality graphics (console), on
     * every device and display. A stored choice is never replaced by it (Prefs.render; renderSetting fills only the unset part)
     */
    Render wtDefault() { return new Render(WT_DEFAULT_OUT, WT_DEFAULT_PCT, true); }
    static final String WT_DEFAULT_OUT = "1920x1080";
    static final int WT_DEFAULT_PCT = 50;
    /** The pick of a console setting, null for Original or none */
    private int[] wtPickOf(Render r) {
        int i = wtSlotIndex(r.pct);
        return r.out.equals("original") || i < 0 || size(r.out) == null ? null : wtPick(size(r.out)[1], WT_SLOTS[i]);
    }
    /** The heavy rule: the crop is the top entry's width (3840) */
    boolean wtHeavy(Render r) {
        if (r.out.equals("original")) return false;
        int[] k = r.quality ? wtPickOf(r) : null, c = r.quality ? (k == null ? null : new int[] {k[1], k[2]}) : wtCrop(size(r.out)[1], wtHandheld(), false);
        return c != null && c[0] >= renderCap()[0];
    }
    /** A Resolution choice's label for the current setting: Original as render_res_original (handheld: the family's own height as render_res_height), "%dp", heavyFmt around a 3840 crop at the quality it gets */
    String wtOutLabel(String out, Render cur, String heightFmt, String originalFmt, String heavyFmt) {
        if (out.equals("original")) return cur.quality ? String.format(Locale.ROOT, originalFmt, renderOriginal()[1]) : String.format(Locale.ROOT, heightFmt, wtOwnH(false));
        String l = String.format(Locale.ROOT, heightFmt, size(out)[1]);
        return wtHeavy(wtNormal(out, cur.pct, cur.quality)) ? String.format(Locale.ROOT, heavyFmt, l) : l;
    }
    /**
     * An Upscaling quality choice's label at the current Resolution: names[its slot position]; a slot whose render-factor row asks another percent says it (Native at 95 %:
     * "Quality 95 %", names[1]); heavyFmt around a 3840 crop
     */
    String wtPctLabel(int pct, Render cur, String[] names, String heavyFmt) {
        int i = wtSlotIndex(pct); String n = i >= 0 && i < names.length ? names[i] : pct + " %";
        if (i >= 0) for (int[] r : wtFrs()) if (r[0] == WT_SLOTS[i] && r[1] != r[0]) n = (r[0] == 100 && names.length > 1 ? names[1] : n) + " " + r[1] + " %";
        return wtHeavy(new Render(cur.out, pct, cur.quality)) ? String.format(Locale.ROOT, heavyFmt, n) : n;
    }
    /**
     * The host's lines: DM_WINDOW_SIZE (T or original), DM_GFX_QUALITY, DM_OPMODE, and docked the picked index (DM_DOCKED_SR_IDX; Original the game's own 7) with
     * DM_DOCKED_RENDER_PCT for a render-factor pick (loader.c window_table_sr)
     */
    List<String> wtEnv(Render r) {
        List<String> l = new ArrayList<>(List.of("DM_WINDOW_SIZE=" + r.out, "DM_GFX_QUALITY=" + (r.quality ? "quality" : "performance"), "DM_OPMODE=" + (r.quality ? 1 : 0)));
        if (r.quality) {
            int[] k = wtPickOf(r);
            l.add("DM_DOCKED_SR_IDX=" + (k == null ? 7 : k[0]));
            if (k != null && k[3] > 0) l.add("DM_DOCKED_RENDER_PCT=" + k[3]);
        }
        return l;
    }

    /** The host's lines for a setting: DM_WINDOW_SIZE, DM_RENDER_PCT and DM_GFX_QUALITY (hle_render.c; the loader picks the render target pool from the first two) */
    static List<String> renderEnv(Render r) {
        return List.of("DM_WINDOW_SIZE=" + r.out, "DM_RENDER_PCT=" + r.pct, "DM_GFX_QUALITY=" + (r.quality ? "quality" : "performance"));
    }
    /** The output height the in-game panel sends (Native.renderSet): 0 for Original */
    int renderOutH(Render r) { return r.out.equals("original") ? 0 : renderOut(r.out)[1]; }
    /**
     * The in-game panel's live call for a pick (Native.renderSet): the output height (0 for Original), the render scale and the graphics quality (1 Quality, 0 Performance), each
     * -1 when the pick leaves it as it was; null when nothing changed. All three apply at once; the pool size the game started with never changes (renderRestartNote)
     */
    int[] renderLive(Render was, Render pick) {
        if (pick.equals(was)) return null;
        return new int[] {pick.out.equals(was.out) ? -1 : renderOutH(pick), pick.pct == was.pct ? -1 : pick.pct, pick.quality == was.quality ? -1 : pick.quality ? 1 : 0};
    }

    /** The render size before any cap, as the host computes it (render_cfg.h rcfg_render: even sides, 33 % exactly a third, 67 % exactly two thirds, 100 % the output) */
    int[] renderSize(Render r) {
        int[] o = renderOut(r.out);
        if (r.pct == 100) return o;
        if (r.pct == 33) return new int[] {o[0] / 3, o[1] / 3};
        int num = r.pct == 67 ? 2 : r.pct == 50 ? 1 : r.pct, den = r.pct == 67 ? 3 : r.pct == 50 ? 2 : 100;
        return new int[] {even(o[0], num, den), even(o[1], num, den)};
    }
    private static int even(int x, int num, int den) { long q = ((long) x * num + den) / (2L * den) * 2; return q < 2 ? 2 : (int) q; }

    /**
     * The render target pool (MiB) the host's loader picks for a setting the game starts with (rt_pool.h rtp_need and rtp_choose, without DM_RT_POOL_MB): the game's own while the
     * render size fits render_cfg's cap and the output is below out_h, else the smallest larger size whose cap holds it (the largest when none does); at least the first larger
     * size on a device of more than 12 GB (lowRam false). 0 without an rt_pool row
     */
    int renderPool(Render r, boolean lowRam) {
        String[] tiers = renderTiers();
        int base, outh;
        try { base = Integer.parseInt(renderField(4)); } catch (NumberFormatException e) { return 0; }
        try { outh = Integer.parseInt(renderField(6)); } catch (NumberFormatException e) { outh = 0; }
        int[] rs = renderSize(r), cap = renderCap();
        int need = rs[0] <= cap[0] && rs[1] <= cap[1] ? -1 : tiers.length - 1;
        if (need >= 0) for (int i = 0; i < tiers.length; i++) { int[] c = size(tiers[i].substring(tiers[i].indexOf('=') + 1)); if (c != null && rs[0] <= c[0] && rs[1] <= c[1]) { need = i; break; } }
        if (outh > 0 && renderOut(r.out)[1] >= outh && need < 0) need = 0;
        if (!lowRam && need < 0 && tiers.length > 0) need = 0;
        return need < 0 ? base : Integer.parseInt(tiers[need].substring(0, tiers[need].indexOf('=')));
    }
    /** The render size cap a pool gives (render_cfg's below the larger sizes: rt_pool.h rtp_cap) */
    int[] renderPoolCap(int mb) {
        int[] cap = renderCap();
        for (String t : renderTiers()) { int eq = t.indexOf('='); if (eq > 0 && mb >= Integer.parseInt(t.substring(0, eq))) cap = size(t.substring(eq + 1)); }
        return cap;
    }

    /**
     * Whether a pick shows the one line "This change will apply on game restart." (render_restart_note): it needs another render target pool than the one that matters now.
     * In the in-game panel (running: the setting the game started with): the pick's render size is above the started pool's cap, so the host clamps it until the next start
     * (hle_render.c pend_set). In Game settings (running null, no game runs; before: the setting stored before the pick): the pick needs another pool size than the stored one
     */
    boolean renderRestartNote(Render pick, Render running, Render before, boolean lowRam) {
        if (wtQuality()) return running != null && !pick.equals(running);   // start-only: any change while the game runs applies at the next start
        if (renderTiers().length == 0) return false;   // no rt_pool row: no pool to change
        if (running != null) { int[] cap = renderPoolCap(renderPool(running, lowRam)), rs = renderSize(pick); return rs[0] > cap[0] || rs[1] > cap[1]; }
        return before != null && renderPool(before, lowRam) != renderPool(pick, lowRam);
    }

    /** Whether any game of this APK has Game resolution (Settings shows its default only then) */
    static boolean anyResolution() { for (Profile p : all()) if (p.hasResolution()) return true; return false; }

    Profile(String titleId, String name, int shaderTotal, String shaderInputs, String builds, String reqs, String status) {
        this.reqs = reqs;
        this.status = status;
        this.titleId = titleId;
        this.name = name;
        this.shaderTotal = shaderTotal;
        this.shaderInputs = shaderInputs;
        this.builds = builds;
    }

    /** The profiles of a BuildConfig.NX_PROFILES table; a malformed line is skipped */
    static List<Profile> parse(String table) {
        List<Profile> out = new ArrayList<>();
        for (String line : table.split("\n")) {
            String[] c = line.split("\t", -1);
            if (c.length < 5 || !c[0].matches("[0-9A-F]{16}")) continue;
            int total;
            try { total = Integer.parseInt(c[2]); } catch (NumberFormatException e) { total = 0; }
            Profile p = new Profile(c[0], c[1].isEmpty() ? c[0] : c[1], total, c[3], c[4], c.length > 5 ? c[5] : "", c.length > 6 ? c[6] : "");
            p.delta = c.length > 7 ? c[7] : "";
            p.stamp = c.length > 8 ? c[8] : "";
            p.resolution = c.length > 9 ? c[9] : "";
            int labelStart = p.resolution.indexOf(';');
            if (p.resolution.startsWith("scale:") && labelStart >= 0) {
                p.scaleLabels = p.resolution.substring(labelStart + 1);
                p.resolution = p.resolution.substring(0, labelStart);
            } else if (p.resolution.startsWith("window;")) {
                p.windowChoices = p.resolution.substring(labelStart + 1);
                p.resolution = "window";
            }
            p.romfsChecks = c.length > 10 ? c[10] : "";
            if (c.length > 11 && !c[11].isEmpty()) p.gpuTs = c[11];
            p.window = c.length > 12 ? c[12] : "";
            p.floatStep = c.length > 13 && c[13].equals("step");
            p.decoupled = p.floatStep || (c.length > 13 && c[13].equals("1"));
            p.frameSkip = c.length > 13 && c[13].equals("skip");
            p.drs = c.length > 14 && c[14].equals("1");
            try { p.fpsLimit = c.length > 15 && !c[15].isEmpty() ? Math.max(0, Integer.parseInt(c[15])) : 0; } catch (NumberFormatException e) { p.fpsLimit = 0; }
            p.dlss = c.length > 16 && c[16].equals("1");
            p.presentOnly = c.length > 17 && c[17].equals("1");
            p.steps = c.length > 18 && c[18].equals("1");
            p.vegetationDetail = c.length > 19 && c[19].equals("1");
            p.options = parseOptions(c.length > 20 ? c[20] : "");
            p.scenes = c.length > 21 ? c[21] : "";
            p.presets = c.length > 22 ? c[22] : "";
            p.skipLayers = c.length > 23 ? c[23] : "";
            p.recommend = c.length > 24 ? c[24] : "";
            p.variants = c.length > 25 ? c[25] : "";
            p.presetFrom = c.length > 26 ? c[26] : "";
            p.linkPlay = c.length > 27 && c[27].equals("1");
            p.cameraAspects = c.length > 28 ? c[28] : "";
            p.timeOfDay = c.length > 29 && c[29].equals("1");
            p.cheats = c.length > 30 && c[30].equals("1");
            p.mods = c.length > 31 && c[31].equals("1");
            p.variantMods = c.length > 32 ? c[32] : "";
            p.fpsOwn = c.length > 33 && !c[33].isEmpty() ? Integer.parseInt(c[33]) : 0;
            p.noShaderStep = c.length > 34 && c[34].equals("1");
            p.touchMouse = c.length > 35 && c[35].equals("1");
            p.profileMode = c.length > 37 && c[37].equals("1");
            p.highRate = c.length > 36 && c[36].equals("1");
            out.add(p);
        }
        return Collections.unmodifiableList(out);
    }

    /** The rates above 60 a high_rate game's frame limit list adds (Prefs.paceCaps), fastest first */
    static final int[] HIGH_CAPS = {120, 90};
    /** A limited game's frame limit choices: caps (Prefs.PACE_CAPS: 0 = 60, then the lower ones), and for a high_rate game first the HIGH_CAPS that the display's fastest
     *  mode reaches (maxHz: held to Android's peak refresh setting, Prefs.maxHz; 0 = not known), so a 60 Hz display shows the same list as before and a 120 Hz one 120 and 90 too */
    static int[] paceCaps(int[] caps, boolean high, float maxHz) {
        int n = 0; int[] hi = new int[HIGH_CAPS.length];
        if (high) for (int v : HIGH_CAPS) if (maxHz >= v - 1) hi[n++] = v;
        int[] out = new int[n + caps.length];
        System.arraycopy(hi, 0, out, 0, n); System.arraycopy(caps, 0, out, n, caps.length);
        return out;
    }
    /** The frame limit that applies: the saved one (Prefs.paceCap) where the list (paceCaps) offers it, else 0 (60). A saved 120 or 90 on a display with no mode for it
     *  is 60 at launch, in Game settings and in the in-game panel alike; the saved value stays, so it applies again on a display that has the mode */
    static int effectiveCap(int saved, int[] offered) { for (int v : offered) if (v == saved) return saved; return 0; }
    /** A limited game's frame limit as the Recommended settings row shows it (Prefs.recStates; the name Recommend stores, "60" for 0): the limit that applies (effectiveCap),
     *  as at launch, in Game settings and in the in-game panel, not the saved one */
    static String paceName(int saved, int[] offered) { int v = effectiveCap(saved, offered); return v <= 0 ? "60" : String.valueOf(v); }

    /** The games added later (GamePacks, set by NxApp as Words.source is); none outside the app, so the JVM tests need no Android classes */
    static class Packs {
        String rows() { return ""; }
        boolean has(String titleId) { return false; }
        void tools(Map<String, byte[]> out) {}
    }
    static Packs packs = new Packs();

    private static List<Profile> all;

    /** The games this APK runs, in build.gradle's order (the first is the default) */
    static synchronized List<Profile> all() {
        if (all == null) all = parse(BuildConfig.NX_PROFILES + packs.rows());   // and the games added later (GamePacks)
        return all;
    }

    /** The list again, after a game pack came in (GamePacks) */
    static synchronized void reload() { all = null; }

    /** This APK's profile of a title ID, null when it has none */
    static Profile of(String titleId) {
        for (Profile p : all()) if (p.titleId.equals(titleId)) return p;
        if (!packs.has(titleId)) return null;
        reload();   // a pack another process installed after this one read the list
        for (Profile p : all()) if (p.titleId.equals(titleId)) return p;
        return null;
    }

    /** The default game (the first): the graphics self-test runs its host */
    static Profile first() { return all().get(0); }

    /**
     * Why this APK cannot run a title, in one plain sentence (null when it has its profile). Nothing inside this app can fix it (the host has the profile compiled in),
     * so the sentence says what to get and no button offers Prepare or Retry. name: the game's name when known (a pack's, a job's), else null. The title IDs this app
     * runs are in Settings › About
     */
    static String missing(String titleId, String name) {
        if (of(titleId) != null) return null;
        Profile other = otherPrograms(titleId).isEmpty() ? null : otherPrograms(titleId).get(0);
        if (other != null)   // a dump of the game alone, whose other program (a Switch 2 Edition) this APK runs: say what the dump lacks (Pack.playableIdOf)
            return Words.s("err_dump_has_only_switch_game", "These game files have only the Switch game (%1$s). This app version runs its %2$s (%3$s), program %4$s of the game, which they do not hold. Dump the game again with its Nintendo Switch 2 Edition upgrade, so that program %4$s is there too, then add that.", titleId, other.name, other.titleId, program(other.titleId));
        return notIncluded(titleId, name);
    }

    /** missing's sentence for a title this APK has no profile of, whatever else it has (a dump that holds the other program says only this: DumpLayout.find) */
    static String notIncluded(String titleId, String name) {
        return Words.s("err_app_does_not_include", "This app version does not include %1$s (%2$s). Install a build that includes it.", name == null || name.isEmpty() || name.equals(titleId) ? Words.s("err_this_game", "this game") : name, titleId);
    }

    /** A title ID without its platform byte (01 Switch, 04 Switch 2): scripts/pack_dump.py TITLE_NUMBER */
    static final long TITLE_NUMBER = 0x00FFFFFFFFFFFFFFL;

    /** The program index of a program ID: its low byte (0 for the game itself, 1 for a Switch 2 Edition's program beside it) */
    static int program(String titleId) {
        try { return (int) (Long.parseUnsignedLong(titleId, 16) & 0xFF); } catch (NumberFormatException e) { return 0; }
    }

    /**
     * This APK's profiles of other programs of titleId's application, lowest program first: program n &gt; 0's ID is the application's with n in its low byte, under
     * its own platform byte (Super Mario Bros. Wonder - Nintendo Switch 2 Edition, 040015100B514001, is program 1 of 010015100B514000). Empty for none, and for a
     * title ID that is not a game's own program 0
     */
    static List<Profile> otherPrograms(String titleId) {
        List<Profile> out = new ArrayList<>();
        long app;
        try { app = Long.parseUnsignedLong(titleId, 16); } catch (NumberFormatException e) { return out; }
        if ((app & 0xFF) != 0) return out;
        for (Profile p : all()) {
            long id;
            try { id = Long.parseUnsignedLong(p.titleId, 16); } catch (NumberFormatException e) { continue; }
            if ((id & 0xFF) != 0 && (id & TITLE_NUMBER & ~0xFFL) == (app & TITLE_NUMBER)) out.add(p);
        }
        out.sort((x, y) -> Integer.compare(program(x.titleId), program(y.titleId)));
        return out;
    }

    /** A version of a dump in words: 0 is the base game itself (no update installed; Mario Kart World 1.8.0's supported build), any other an update */
    static String versionName(long version) { return version == 0 ? Words.s("game_the_base_game", "the base game") : "update " + version; }

    /** Which versions of this game the APK supports, as a sentence for a dump it refuses (DumpCheck): its builds, by display version when game.tsv names one */
    String supported() {
        List<String> all = new ArrayList<>();
        for (Long v : buildMap().keySet()) all.add(buildName(v));
        return Words.s("err_app_supports_only", "This app supports %1$s (%2$s) %3$s only.", name, titleId, String.join(Words.s("err_or_word", " or "), all));
    }

    /** The builds this APK supports, in the player's words only ("1.8.0", "update 458752 or the base game"), for a refusal's main text (supported() has the build IDs) */
    String supportedShort() {
        List<String> all = new ArrayList<>();
        for (Long v : buildMap().keySet()) { String d = display(v); all.add(d != null ? d : versionName(v)); }
        return String.join(" or ", all);
    }

    /** One of the profile's builds in words: "1.8.0 (the base game, version 0, main d00e4f399e411d06…)", "update 458752 (main e25c90c1c1366388…)" */
    String buildName(long v) {
        String d = display(v), main = buildMap().getOrDefault(v, Map.of()).get("main");
        String ids = main == null ? "" : "main " + main.substring(0, Math.min(16, main.length())) + "…";
        if (d != null) return d + " (" + (v == 0 ? Words.s("game_the_base_game_version_0", "the base game, version 0") : "update " + v) + (ids.isEmpty() ? "" : ", " + ids) + ")";
        return versionName(v) + (ids.isEmpty() ? "" : " (" + ids + ")");
    }

    /** The display version game.tsv's build row gives a build ("1.8.0"), null when it gives none */
    String display(long v) {
        for (String b : builds.split(";")) {
            String[] c = b.trim().split(" ");
            if (c.length > 1 && c[0].equals(String.valueOf(v))) for (String t : c) if (t.startsWith("@")) return t.substring(1);
        }
        return null;
    }

    /** The profile's builds: version → module → build ID (the first 16 bytes, lower case, as game.tsv writes them) */
    Map<Long, Map<String, String>> buildMap() {
        Map<Long, Map<String, String>> out = new LinkedHashMap<>();
        for (String b : builds.split(";")) {
            String[] c = b.trim().split(" ");
            if (c.length < 2 || !c[0].matches("\\d+")) continue;
            Map<String, String> m = new LinkedHashMap<>();
            for (int i = 1; i < c.length; i++) {
                int eq = c[i].indexOf('=');
                if (eq > 0) m.put(c[i].substring(0, eq), c[i].substring(eq + 1).toLowerCase(Locale.ROOT));
            }
            out.put(Long.parseLong(c[0]), m);
        }
        return out;
    }
}
