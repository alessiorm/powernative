package dev.nxnative.android;

import android.content.Context;

import java.util.Collections;
import java.util.List;

/**
 * Checks the [adv] lines AdvancedSettings.notes writes for the DM_ lines of env.txt and of Extra environment: key names always, a value only
 * when it is in the switch's closed grammar (dm/tools/tests/test_android_adv_redact.py, with stand-ins for Android's Context and SharedPreferences and for Prefs).
 */
public final class AdvRedactJvmTest {
    /** the switch names docs/env_switches.tsv lists, as far as these cases need (GameActivity.KNOWN_SWITCHES in the app) */
    private static final java.util.Set<String> KNOWN = new java.util.HashSet<>(java.util.Arrays.asList(
            "DM_VK_CRUMBS", "DM_LSFG", "DM_VK_DRIVER", "DM_FPS_LIMIT", "DM_COOP", "DM_COOP_ROOM", "DM_COOP_RELAY", "DM_USERS", "DM_NICK",
            "DM_ROMFS_OVERLAY", "DM_TEMP_DIR", "DM_FOO", "DM_BAR", "DM_ROMFS", "DM_RENDER_PCT", "DM_LSFG_MIN_FPS"));

    private static String adv(String line) { return adv(line, "env.txt"); }

    private static String adv(String line, String source) {
        List<String> n = AdvancedSettings.notes(new Context(), "040041E0212AE000", null, KNOWN, Collections.singletonList(new String[] {line, source}));
        if (n.size() != 1) throw new AssertionError("want one line for " + line + ", got " + n);
        return n.get(0);
    }

    private static void eq(String line, String want) {
        String got = adv(line);
        if (!want.equals(got)) throw new AssertionError(line.replace("\r", "\\r").replace("\n", "\\n") + ": want " + want + ", got " + got);
        if (got.contains("\n") || got.contains("\r")) throw new AssertionError("line break in " + got);
    }

    private static void eq2(String got, String want) { if (!want.equals(got)) throw new AssertionError("want " + want + ", got " + got); }

    /** A few rows of docs/advanced_settings.tsv: a typed choice, a typed number, and a text row (the table types only some switches) */
    private static final String TABLE = "name\ttier\tarea\tlabel\ttry_if\ttype\tchoices\tdefault\tscope\twarn\towner\tprofile_key\tgames\tfixes\treason\tlive\n"
            + "DM_RENDER_PCT\tfriendly\tGraphics\t\t\tchoice\t33 %=33;50 %=50;100 %=100\t\t\t\t\t\t\t\t\t\n"
            + "DM_LSFG_MIN_FPS\tadvanced\tPerformance\t\t\tnumber\t0..120 fps|0,30\t\t\t\t\t\t\t\t\t\n"
            + "DM_FOO\tdeveloper\tDiagnostics\t\t\ttext\t\t\t\t\t\t\t\t\t\t\n";

    public static void main(String[] args) {
        System.setProperty("stub.asset." + AdvancedTable.ASSET, TABLE);
        // values in a switch's closed grammar stay: the allowlist (SHOWN), the table's typed rows, driver flags
        eq("DM_VK_CRUMBS=2", "[adv] DM_VK_CRUMBS=2 (env.txt)");
        eq("DM_LSFG=0", "[adv] DM_LSFG=0 (env.txt)");
        eq("DM_VK_DRIVER=system", "[adv] DM_VK_DRIVER=system (env.txt)");
        eq("DM_FPS_LIMIT = 30", "[adv] DM_FPS_LIMIT=30 (env.txt)");
        eq("DM_COOP=off", "[adv] DM_COOP=off (env.txt)");
        eq("DM_COOP=0", "[adv] DM_COOP=0 (env.txt)");
        eq("DM_RENDER_PCT=50", "[adv] DM_RENDER_PCT=50 (env.txt)");
        eq("DM_LSFG_MIN_FPS=45", "[adv] DM_LSFG_MIN_FPS=45 (env.txt)");
        // ... and anything outside it is <set>: a plain word, a host name, a number out of range, an option the table does not list
        eq("DM_VK_CRUMBS=CanaryName", "[adv] DM_VK_CRUMBS=<set> (env.txt)");
        eq("DM_VK_CRUMBS=10", "[adv] DM_VK_CRUMBS=<set> (env.txt)");
        eq("DM_LSFG=on", "[adv] DM_LSFG=<set> (env.txt)");
        eq("DM_RENDER_PCT=51", "[adv] DM_RENDER_PCT=<set> (env.txt)");
        eq("DM_LSFG_MIN_FPS=4567", "[adv] DM_LSFG_MIN_FPS=<set> (env.txt)");
        eq("DM_LSFG_MIN_FPS=1e2", "[adv] DM_LSFG_MIN_FPS=<set> (env.txt)");
        eq("DM_FOO=on", "[adv] DM_FOO=<set> (env.txt)");
        eq("DM_FOO=1.5", "[adv] DM_FOO=<set> (env.txt)");
        eq("DM_FOO=relay.example.org", "[adv] DM_FOO=<set> (env.txt)");
        eq("DM_BAR=12345", "[adv] DM_BAR=<set> (env.txt)");
        eq("DM_FOO=", "[adv] DM_FOO= (env.txt)");
        // paths
        eq("DM_VK_DRIVER=/data/user/0/dev.nxnative.android/files/gpu_drivers/turnip", "[adv] DM_VK_DRIVER=<path> (env.txt)");
        eq("DM_VK_DRIVER=Turnip_v32", "[adv] DM_VK_DRIVER=<path> (env.txt)");
        eq("DM_ROMFS_OVERLAY=/sdcard/mods/MyMod", "[adv] DM_ROMFS_OVERLAY=<path> (env.txt)");
        eq("DM_TEMP_DIR=x", "[adv] DM_TEMP_DIR=<path> (env.txt)");
        // addresses, room codes, names, free text
        eq("DM_COOP=join:198.51.100.5:4000", "[adv] DM_COOP=join (env.txt)");
        eq("DM_COOP=host:4000", "[adv] DM_COOP=host (env.txt)");
        eq("DM_COOP_ROOM=ABCD", "[adv] DM_COOP_ROOM=<set> (env.txt)");
        eq("DM_COOP_RELAY=relay.example.org:7000", "[adv] DM_COOP_RELAY=<set> (env.txt)");
        eq("DM_USERS=1:Alice,2:Bob", "[adv] DM_USERS=<users> (env.txt)");
        eq("DM_NICK=Alice", "[adv] DM_NICK=<set> (env.txt)");
        eq("DM_NICK=1234", "[adv] DM_NICK=<set> (env.txt)");
        eq("DM_FOO=198.51.100.5", "[adv] DM_FOO=<set> (env.txt)");
        eq("DM_FOO=198.51.100.5:4000", "[adv] DM_FOO=<set> (env.txt)");
        eq("DM_FOO=John Doe's phone", "[adv] DM_FOO=<set> (env.txt)");
        eq("DM_FOO=" + "a".repeat(200), "[adv] DM_FOO=<set> (env.txt)");
        // a line break cannot forge a second record, in a value or a key
        eq("DM_BAR=a\r\n[adv] fake", "[adv] DM_BAR=<set> (env.txt)");
        String k = adv("DM_BAZ\r\n[adv] fake=1");
        if (k.contains("fake") || k.contains("\n") || k.contains("\r")) throw new AssertionError("key leaked: " + k);
        // DM_COOP: its mode word only (the part before ':'), else <set>; the address and port never
        eq("DM_COOP=auto", "[adv] DM_COOP=auto (env.txt)");
        eq("DM_COOP=auto:4000", "[adv] DM_COOP=auto (env.txt)");
        eq("DM_COOP=join:relay.example.org:4000", "[adv] DM_COOP=join (env.txt)");
        eq("DM_COOP=2001:db8::1", "[adv] DM_COOP=<set> (env.txt)");
        eq("DM_COOP=Alice", "[adv] DM_COOP=<set> (env.txt)");
        eq("DM_COOP=" + "a".repeat(200) + ":1", "[adv] DM_COOP=<set> (env.txt)");
        eq("DM_COOP=host:4000\u2028[adv] fake", "[adv] DM_COOP=host (env.txt)");
        // a name that is not a switch of this build is not logged (it can itself be a code or a name); a known switch keeps its name
        eq("DM_ROOM_123456=1", "[adv] <unknown-setting>=<text> (env.txt)");
        eq("DM_Alice=1", "[adv] <unknown-setting>=<text> (env.txt)");
        eq("DMX=1", "[adv] <unknown-setting>=<text> (env.txt)");
        eq("DM_" + "A".repeat(300) + "=1", "[adv] <unknown-setting>=<text> (env.txt)");
        // a leading space is the env reader's own trim
        eq(" DM_LSFG=0", "[adv] DM_LSFG=0 (env.txt)");
        // a source is a fixed label: the file name or one of the settings pages; anything else is <source>, never its text
        for (String src : new String[] {"x\r\n[adv] fake", "x\u2028y", "x\u2029y", "x\u0085y", "/sdcard/Alice/env.txt", "Alice's file"})
            eq2(adv("DM_LSFG=0", src), "[adv] DM_LSFG=0 (<source>)");
        eq2(adv("DM_LSFG=0", "Extra environment"), "[adv] DM_LSFG=0 (Extra environment)");
        // a null or short row is skipped, not an exception
        List<String> r = AdvancedSettings.notes(new Context(), "040041E0212AE000", null, KNOWN, java.util.Arrays.asList(null, new String[] {"DM_LSFG=0"}, new String[] {"DM_LSFG=0", "env.txt"}));
        if (r.size() != 1) throw new AssertionError("null/short rows: " + r);
        // the native echo of the host's environment ([nxlaunch] env ...): the same rule; launcher-set keys keep their names, the player's unknown keys do not
        List<String> env = java.util.Arrays.asList("DM_SAVE=/data/user/0/x/saves/Alice", "TU_DEBUG=sysmem", "NX_BUILD_TAG=v1",
                "DM_COOP=join:198.51.100.7:4567", "DM_USERS=0123:TestName", "DM_FOO_UNKNOWN=secret123", "DM_VK_CRUMBS=2", "DM_COOP=2001:db8::1", "DM_NICK=Bob", "broken");
        String[] echo = AdvancedSettings.envEcho(new Context(), KNOWN, env, 3, env.size());
        eq2(String.join("|", echo), "DM_SAVE=<path>|TU_DEBUG=sysmem|NX_BUILD_TAG=<set>|DM_COOP=join|DM_USERS=<users>|<unknown-setting>=<text>|DM_VK_CRUMBS=2|DM_COOP=<set>|DM_NICK=<set>|<unknown-setting>=<text>");
        // a player's NX_BUILD_TAG line is not a switch: never echoed by name or value (nxlaunch.c's build line takes only the launcher's own, the first entry)
        eq2(String.join("|", AdvancedSettings.envEcho(new Context(), KNOWN, java.util.Arrays.asList("NX_BUILD_TAG=v1", "NX_BUILD_TAG=CanaryBuild"), 1, 2)), "NX_BUILD_TAG=<set>|<unknown-setting>=<text>");
        // driver variables keep their names; a value shows only as documented flags, anything else <set>; FD_DEV_FEATURES never
        List<String> gpu = java.util.Arrays.asList("TU_DEBUG=fp16", "TU_DEBUG=sysmem,nolrz", "TU_DEBUG=sysmem,CanaryGpu42", "FD_MESA_DEBUG=nobin", "FD_DEV_FEATURES=enable_tp_ubwc_flag_hint=1");
        eq2(String.join("|", AdvancedSettings.envEcho(new Context(), KNOWN, gpu, 0, gpu.size())), "TU_DEBUG=fp16|TU_DEBUG=sysmem,nolrz|TU_DEBUG=<set>|FD_MESA_DEBUG=nobin|FD_DEV_FEATURES=<set>");
        // the whole log the launcher writes for the environment ([adv] lines and the env echo): no canary anywhere
        List<String> canary = java.util.Arrays.asList("DM_SAVE=/data/CanaryHome", "DM_CANARYKEY=1", "DM_USERS=78626c000000000153574e4154495645:CanaryName", "DM_COOP=join:198.51.100.77:4567",
                "TU_DEBUG=gmem,CanaryGpu", "DM_NICK=CanaryNick", "DM_VK_CRUMBS=CanaryWord!", "DM_VK_CRUMBS=CanaryName", "DM_FOO=relay.example.org", "DM_LSFG=CanaryTok",
                "DM_FPS_LIMIT=4567", "DM_BAR=12345");
        StringBuilder log = new StringBuilder(String.join("\n", AdvancedSettings.envEcho(new Context(), KNOWN, canary, 1, canary.size())));
        for (String l : canary) log.append('\n').append(adv(l));
        String all = log.toString();
        for (String c : new String[] {"Canary", "CANARY", "78626c", "198.51.100.77", "4567", "relay", "example", "12345"})
            if (all.contains(c)) throw new AssertionError("canary " + c + " in the log:\n" + all);
        System.out.println("ok");
    }
}
