package dev.nxnative.android;

import java.io.File;
import java.util.List;

/**
 * NspPlan on the JVM, run by dm/tools/tests/test_android_nspplan.py: key files told apart (made-up values, never real keys: a prod.keys needs header_key and a
 * master key, a title.keys only rights ID = key lines, either swapped is named, binary and odd lines refused without showing them), and nx_extract --contents
 * output read into a plan (base, newest update, this game's DLC; no base game, two games refused; [RED] lines are the caller's) with the steps' arguments and folders.
 * Prints "ok &lt;n&gt;" and exits 0, or the first failure and exits 1.
 */
public final class NspPlanJvmTest {
    private static int n;

    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
        n++;
    }

    static String hex(int len, char c) { return String.valueOf(c).repeat(len); }

    public static void main(String[] a) {
        String prod = "header_key = " + hex(64, '0') + "\r\nmaster_key_00 = " + hex(32, 'a') + "\n; comment\n\nkey_area_key_application_00 = " + hex(32, 'B') + "\n";
        String title = hex(32, '1') + " = " + hex(32, '2') + "\n" + hex(32, '3') + "=" + hex(32, '4') + "\n";
        check(NspPlan.checkKeys(prod, false) == null, "prod.keys accepted");
        check(NspPlan.checkKeys("﻿" + prod, false) == null, "prod.keys with a BOM accepted");
        check(NspPlan.checkKeys(title, true) == null, "title.keys accepted");
        String e = NspPlan.checkKeys(title, false);
        check(e != null && e.contains("title.keys file"), "title.keys as prod.keys named: " + e);
        check(NspPlan.checkKeys(prod, true) != null, "prod.keys as title.keys refused");
        check(NspPlan.checkKeys("master_key_00 = " + hex(32, 'a') + "\n", false).contains("header_key"), "no header_key named");
        check(NspPlan.checkKeys("header_key = " + hex(64, '0') + "\n", false).contains("master keys"), "no master key named");
        e = NspPlan.checkKeys(prod + "secret_value_here\n", false);
        check(e != null && e.contains("line 6") && !e.contains("secret"), "odd line refused by number only: " + e);
        check(NspPlan.checkKeys("header_key = 00\0\0", false) != null, "binary refused");
        check(NspPlan.checkKeys("", true) != null, "empty title.keys refused");

        File base = new File("/s/Game.nsp"), upd = new File("/s/Game [UPD].nsp"), dlc = new File("/s/Game [DLC].nsp"), merged = new File("/s/All.xci");
        String out = "package 0 Game.nsp\ncontent Application 0100A00012340000 0\n"
                + "package 1 Game [UPD].nsp\ncontent Patch 0100A00012340800 65536\ncontent Patch 0100A00012340800 131072\n"
                + "package 2 Game [DLC].nsp\ncontent AddOnContent 0100A00012341001 0\ncontent AddOnContent 0100B00000001001 0\n";
        NspPlan p = NspPlan.of(List.of(base, upd, dlc), out);
        check(p.error == null, "plan: " + p.error);
        check(p.app == 0x0100A00012340000L && base.equals(p.base) && upd.equals(p.update) && p.version == 131072, "base and newest update");
        check(p.dlc.size() == 1 && dlc.equals(p.dlc.get(0x0100A00012341001L)), "this game's DLC only: " + p.dlc);
        check(p.notes.size() == 2, "older update and other DLC noted: " + p.notes);
        List<NspPlan.Step> s = p.steps(new File("/g/0100A00012340000"));
        check(s.size() == 2, "two steps");
        check(s.get(0).out.equals(new File("/g/0100A00012340000/updates/131072")), "update folder: " + s.get(0).out);
        check(s.get(0).args.equals(List.of(base.getPath(), upd.getPath(), s.get(0).out.getPath(), "--dump", "--app", "0100A00012340000")), "game args: " + s.get(0).args);
        check(s.get(0).inputs.equals(List.of(base, upd)), "inputs");
        check(s.get(1).out.equals(new File("/g/0100A00012340000/dlc/0100A00012341001/0/romfs")), "DLC folder: " + s.get(1).out);
        check(s.get(1).args.equals(List.of("--aoc", dlc.getPath(), s.get(1).out.getPath(), "0100A00012341001")), "DLC args: " + s.get(1).args);

        p = NspPlan.of(List.of(merged), "package 0 All.xci\ncontent Application 0100A00012340000 0\ncontent Patch 0100A00012340800 65536\n");
        s = p.steps(new File("/g/x"));
        check(p.error == null && merged.equals(p.base) && merged.equals(p.update) && s.size() == 1 && s.get(0).inputs.size() == 1, "merged package: base and update in one");
        p = NspPlan.of(List.of(base), "package 0 Game.nsp\ncontent Application 0100A00012340000 0\n");
        check(p.update == null && p.steps(new File("/g/x")).get(0).out.equals(new File("/g/x/base")) && p.steps(new File("/g/x")).get(0).args.get(1).equals("-"), "base alone: base/, no update");
        check(NspPlan.of(List.of(upd), "package 0 u\ncontent Patch 0100A00012340800 65536\n").error.contains("base game"), "update without its base refused");
        check(NspPlan.of(List.of(base, dlc), "package 0 a\ncontent Application 0100A00012340000 0\npackage 1 b\ncontent Application 0100B00000000000 0\n").error.contains("more than one game"), "two games refused");
        p = NspPlan.of(List.of(base), "package 0 Game.nsp\n[RED] 0123.tik is not a common ticket; supply the title key separately\ncontent Application 0100A00012340000 0\n");
        check(p.error == null && base.equals(p.base), "a [RED] line between the contents is left to the caller");
        System.out.println("ok " + n);
    }
}
