package dev.nxnative.android;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import java.util.TreeSet;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * The plain-Java half of NspExtract (no Android classes: NspPlanJvmTest runs it on the JVM): whether a picked file is a key file, and what to extract from the picked
 * .nsp / .xci files, read from nx_extract --contents ("package &lt;i&gt; &lt;name&gt;", then "content &lt;type&gt; &lt;title ID&gt; &lt;version&gt;" lines; Program.cs).
 * One game per add: its base game (an Application content; the base is needed, nx_extract lays an update over it), its newest update (a Patch of title ID + 0x800)
 * and its DLC (AddOnContent of title ID + 0x1000 + 1 … 2000, as pack_dump.py checks). Each package may hold several (a merged NSP, a cartridge with its update).
 * The steps write the dump layout of scripts/pack_dump.py under the game's folder: updates/&lt;version&gt;/exefs + romfs (base/ when there is no update), and
 * dlc/&lt;DLC title ID&gt;/0/romfs.
 */
final class NspPlan {
    private NspPlan() {}

    // ---- Key files (their contents are never logged or shown: the messages name a line number at most) ----

    private static final Pattern PROD_LINE = Pattern.compile("([a-z0-9_]+)\\s*[=,]\\s*([0-9a-fA-F]+)");
    private static final Pattern TITLE_LINE = Pattern.compile("[0-9a-fA-F]{32}\\s*[=,]\\s*[0-9a-fA-F]{32}");

    /** null when text is a prod.keys (title false: name = hex lines with header_key and a master key) or a title.keys (rights ID = title key lines); else why not */
    static String checkKeys(String text, boolean title) {
        if (text.indexOf('\0') >= 0) return "That is not a key file (it is not text).";
        if (text.startsWith("﻿")) text = text.substring(1);
        int n = 0, line = 0;
        boolean header = false, master = false, titleLike = false;
        for (String raw : text.split("\r?\n|\r")) {
            line++;
            String l = raw.trim();
            if (l.isEmpty() || l.startsWith(";") || l.startsWith("#") || l.startsWith("//")) continue;
            if (title) {
                if (!TITLE_LINE.matcher(l).matches()) return "That is not a title.keys file: line " + line + " is not \"rights ID = title key\".";
                n++;
                continue;
            }
            if (TITLE_LINE.matcher(l).matches()) { titleLike = true; continue; }   // a rights ID is hex, which the name pattern would take too
            Matcher m = PROD_LINE.matcher(l.toLowerCase(Locale.ROOT));
            if (!m.matches()) return "That is not a prod.keys file: line " + line + " is not \"name = value\".";
            n++;
            if (m.group(1).equals("header_key") && m.group(2).length() == 64) header = true;
            if (m.group(1).startsWith("master_key_") || m.group(1).startsWith("key_area_key_application_")) master = true;
        }
        if (title) return n > 0 ? null : "That title.keys file has no keys in it.";
        if (titleLike && n == 0) return "That is a title.keys file. Import it as title.keys; prod.keys is the other file from your console.";
        if (titleLike) return "That is not a prod.keys file: it mixes in title key lines.";
        if (!header || !master) return "That prod.keys file lacks " + (!header ? "header_key" : "the master keys") + ": dump it again from your console (Lockpick_RCM).";
        return null;
    }

    // ---- What a set of packages holds ----

    /** One content meta of a package */
    static final class Content {
        final File file;
        final String type;
        final long titleId, version;

        Content(File file, String type, long titleId, long version) { this.file = file; this.type = type; this.titleId = titleId; this.version = version; }
    }

    static String hex(long id) { return String.format(Locale.ROOT, "%016X", id); }

    /** The plan: the game, its update (null: none), its DLC; error when there is nothing to extract (in a sentence), notes for what is left out */
    String error;
    long app;
    File base, update;
    long version;   // the update's, 0 for the base game alone
    final Map<Long, File> dlc = new TreeMap<>();
    final List<String> notes = new ArrayList<>();

    /** Reads --contents output for files (in the order given to it). Its [RED] lines are the caller's (a failed run: exit code 5 or 6; a personalized ticket is one too, and the run goes on) */
    static NspPlan of(List<File> files, String contents) {
        NspPlan p = new NspPlan();
        List<Content> all = new ArrayList<>();
        File cur = null;
        for (String l : contents.split("\n")) {
            l = l.trim();
            String[] w = l.split(" ");
            if (w.length >= 3 && w[0].equals("package")) {
                int i;
                try { i = Integer.parseInt(w[1]); } catch (NumberFormatException e) { continue; }
                cur = i >= 0 && i < files.size() ? files.get(i) : null;
            } else if (w.length == 4 && w[0].equals("content") && cur != null) {
                try { all.add(new Content(cur, w[1], Long.parseUnsignedLong(w[2], 16), Long.parseLong(w[3]))); } catch (NumberFormatException e) { /* not a content line */ }
            }
        }
        TreeSet<Long> apps = new TreeSet<>();
        for (Content c : all) if (c.type.equals("Application")) apps.add(c.titleId);
        if (apps.isEmpty()) { p.error = "None of these files is a base game. Pick the game's own .nsp or .xci too (with its update and DLC files, if you have them)."; return p; }
        if (apps.size() > 1) {
            List<String> ids = new ArrayList<>();
            for (long a : apps) ids.add(hex(a));
            p.error = "These files hold more than one game (" + String.join(", ", ids) + "). Add one game at a time.";
            return p;
        }
        p.app = apps.first();
        for (Content c : all) {
            if (c.type.equals("Application")) { if (p.base == null) p.base = c.file; }
            else if (c.type.equals("Patch") && c.titleId == p.app + 0x800) {
                if (p.update == null || c.version > p.version) { if (p.update != null) p.notes.add("left out: the older update " + p.version); p.update = c.file; p.version = c.version; }
                else p.notes.add("left out: the older update " + c.version);
            } else if (c.type.equals("AddOnContent") && c.titleId - p.app - 0x1000 > 0 && c.titleId - p.app - 0x1000 <= 2000) p.dlc.put(c.titleId, c.file);
            else if (!c.type.equals("Delta")) p.notes.add("left out: " + c.file.getName() + " (" + c.type + " " + hex(c.titleId) + ", not of this game)");
        }
        return p;
    }

    /** One run of nx_extract: its arguments after the keys path, and the folder it writes */
    static final class Step {
        final String what;
        final File out;
        final List<String> args = new ArrayList<>();
        final List<File> inputs = new ArrayList<>();

        Step(String what, File out) { this.what = what; this.out = out; }
    }

    /** The steps into the game's folder (…/games/&lt;title ID&gt;): the game (base and update), then each DLC */
    List<Step> steps(File game) {
        List<Step> out = new ArrayList<>();
        Step g = new Step(update != null ? "the game with update " + version : "the game", new File(game, update != null ? "updates/" + version : "base"));
        g.args.add(base.getPath());
        g.args.add(update != null ? update.getPath() : "-");
        g.args.add(g.out.getPath());
        g.args.add("--dump");
        g.args.add("--app");
        g.args.add(hex(app));
        g.inputs.add(base);
        if (update != null && !update.equals(base)) g.inputs.add(update);
        out.add(g);
        for (Map.Entry<Long, File> d : dlc.entrySet()) {
            Step s = new Step("DLC " + hex(d.getKey()), new File(game, "dlc/" + hex(d.getKey()) + "/0/romfs"));
            s.args.add("--aoc");
            s.args.add(d.getValue().getPath());
            s.args.add(s.out.getPath());
            s.args.add(hex(d.getKey()));
            s.inputs.add(d.getValue());
            out.add(s);
        }
        return out;
    }
}
