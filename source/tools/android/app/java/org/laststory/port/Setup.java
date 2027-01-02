package org.laststory.port;

import android.content.Context;
import android.system.Os;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * The app's folder (Android/data/org.laststory.port/files) and what is in it:
 *
 *   game/          the extracted game (or in the app's folder on the SD card: Card)
 *   fonts/, symbols.tsv, shaderlist.txt
 *   nand/          the player's saves           settings.txt   the player's settings
 *   log.txt        the last run's log           log-previous.txt
 *   undub/, hdtex/ the Japanese voices and the HD textures (Packs), here or beside game/
 *   tests/NAME/    a test: its own settings.txt, saves (nand/), log and pictures
 *
 * Everything but game/, fonts/ and the lists is made here and stays when
 * the app is updated.
 */
final class Setup {
    /** What the check found; ok when missing is 0. */
    static final class Check {
        int files, missing, wrongSize;
        String first = "";
        boolean ok() { return files > 0 && missing == 0 && wrongSize == 0; }
    }

    static File home(Context c) { return c.getExternalFilesDir(null); }

    /** Only names a test script makes; "" for a normal start. */
    static String testName(String s) { return s != null && s.matches("[a-z0-9-]{1,40}") ? s : ""; }

    /** What the app is built for (android.cmake: armv8.2) and this processor does not have; "" when all is there. Only for a warning. */
    static String lacks(String cpuinfo) {
        StringBuilder s = new StringBuilder();
        for (String need : new String[] {"aes", "crc32", "atomics", "asimdrdm"})
            for (String l : cpuinfo.split("\n")) if (l.startsWith("Features") && !(l + " ").contains(" " + need + " ")) { s.append(s.length() > 0 ? " " : "").append(need); break; }
        return s.toString();
    }

    static File runDir(Context c, String test) {
        return test.isEmpty() ? home(c) : new File(home(c), "tests/" + test);
    }

    /** For a script's tests: the lowest brightness, of this window only, so that no setting has to be put back. */
    static void dark(android.app.Activity a) { dark(a.getWindow()); }
    static void dark(android.view.Window w) {
        android.view.WindowManager.LayoutParams p = w.getAttributes();
        p.screenBrightness = android.view.WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_OFF;
        w.setAttributes(p);
    }

    static void write(File f, String text) {
        // beside it, then in its place: an app ended halfway leaves the old one, never half of one
        File part = new File(f.getPath() + ".new");
        try (FileOutputStream o = new FileOutputStream(part)) {
            o.write(text.getBytes(StandardCharsets.UTF_8));
            o.close();
            if (!part.renameTo(f)) throw new IOException("not renamed");
        } catch (IOException e) {
            part.delete();
            android.util.Log.w("laststory", "cannot write " + f + ": " + e);
        }
    }

    static List<String> lines(InputStream in) throws IOException {
        List<String> all = new ArrayList<>();
        try (BufferedReader r = new BufferedReader(new InputStreamReader(in, StandardCharsets.UTF_8))) {
            for (String l; (l = r.readLine()) != null;) all.add(l);
        }
        return all;
    }

    /**
     * Every file the game needs, by name and size (assets/files.txt, written
     * with the app). Once all were found only the few needed first are looked
     * at again.
     */
    static Check check(Context c) throws IOException {
        File home = home(c), marker = new File(home, "checked.txt"), at = Card.place(c);
        List<String> list = list(c);
        String stamp = list.size() + " " + list.hashCode() + (at.equals(home) ? "" : " " + at);
        boolean quick = marker.exists() && lines(new FileInputStream(marker)).contains(stamp);
        Check r = new Check();
        for (String l : list) {
            int tab = l.indexOf('\t');
            if (tab < 0) continue;
            String path = l.substring(tab + 1);
            if (quick && !path.startsWith("game/sys/") && path.startsWith("game/")) continue;
            ++r.files;
            File f = new File(path.startsWith("game/") ? at : home, path);
            long size = f.length();
            if (size == Long.parseLong(l.substring(0, tab))) continue;
            if (r.first.isEmpty()) r.first = path;
            if (size == 0) ++r.missing; else ++r.wrongSize;
        }
        if (r.ok()) { if (!quick) write(marker, stamp + "\n"); }
        else if (quick) { marker.delete(); return check(c); }      // something went: the full count
        return r;
    }

    /** Every file the game needs: "size<tab>path" each. */
    static List<String> list(Context c) throws IOException {
        try { return lines(c.getAssets().open("files.txt")); }
        catch (IOException e) {                               // the app that takes them from the player's disc copy itself (phone.py)
            File f = new File(Card.place(c), "game-files.txt");
            return f.exists() ? lines(new FileInputStream(f)) : new ArrayList<>();
        }
    }

    /** Counts the starts in a row that ended before the game was seen (video.cpp). */
    static File vulkanMark(Context c) { return new File(home(c), "shadercache/vulkan-starting.txt"); }

    /** The shaders translated beforehand and the pipelines known, out of the app, once after each update. Without them the game makes its own. */
    private static void vulkan(Context c) {
        File dir = new File(home(c), "vulkan"), stamp = new File(dir, "version.txt");
        try {
            android.content.pm.PackageInfo p = c.getPackageManager().getPackageInfo(c.getPackageName(), 0);
            String now = p.versionName + " " + p.lastUpdateTime;
            if (!stamp.exists() || !lines(new FileInputStream(stamp)).contains(now)) {
                dir.mkdirs();
                stamp.delete();
                vulkanMark(c).delete();
                for (String name : new String[] {"shaders.spv", "pipelines.txt"}) {
                    File part = new File(dir, name + ".new");
                    try (InputStream in = c.getAssets().open(name); FileOutputStream out = new FileOutputStream(part)) { in.transferTo(out); }
                    if (!part.renameTo(new File(dir, name))) throw new IOException(name + " not renamed");
                }
                // the app without the game brings these too; the other one has them from duo.ps1
                if (Maker.kit(c)) for (String name : new String[] {"portlist.txt", "fonts/font_japanese.bin", "fonts/font_western.bin"}) {
                    File f = new File(home(c), name), part = new File(f.getPath() + ".new");
                    f.getParentFile().mkdirs();
                    try (InputStream in = c.getAssets().open(f.getName()); FileOutputStream out = new FileOutputStream(part)) { in.transferTo(out); }
                    if (!part.renameTo(f)) throw new IOException(name + " not renamed");
                }
                if (!Maker.kit(c)) Maker.leftovers(c);
                write(stamp, now + "\n");
            }
            Os.setenv("WIIKIT_SHADERPACK", new File(dir, "shaders.spv").getPath(), true);
            Os.setenv("WIIKIT_PIPELINES", new File(dir, "pipelines.txt").getPath(), true);
        } catch (Exception e) {
            android.util.Log.w("laststory", "vulkan: " + e);
        }
    }

    /** A test's own settings file (tests/NAME/settings.txt, a script writes it), on top of the player's; names in capitals go to the environment. */
    static void settings(File f, List<String> args) throws Exception {
        if (!f.exists()) return;
        for (String l : lines(new FileInputStream(f))) {
            l = l.trim();
            int eq = l.indexOf('=');
            if (l.startsWith("#") || eq < 1) continue;
            String name = l.substring(0, eq).trim(), value = l.substring(eq + 1).trim();
            if (name.matches("[A-Z][A-Z0-9_]*")) { Os.setenv(name, value, true); continue; }
            boolean yes = value.equalsIgnoreCase("yes");
            switch (name) {
                case "in-between": Os.setenv("WIIKIT_INBETWEEN", yes ? "1" : "0", true); break;
                case "true-60": Os.setenv("TLS_60", yes ? "1" : value.equalsIgnoreCase("room") ? "2" : "0", true); break;
                case "even-motion": Os.setenv("WIIKIT_IBHOLD", yes ? "1" : "0", true); break;
                case "pixel-shift": Os.setenv("WIIKIT_PIXELSHIFT", yes ? "1" : "0", true); break;
                case "face-buttons": Os.setenv("WIIKIT_FACE", value.equalsIgnoreCase("position") ? "position" : "label", true); break;
                case "slowdown-recorder": if (yes) Os.unsetenv("WIIKIT_SLOWOFF"); else Os.setenv("WIIKIT_SLOWOFF", "1", true); break;
                case "cutscenes-60": Os.setenv("WIIKIT_IBSCENES", yes ? "1" : "0", true); break;
                case "resolution": if (value.matches("[0-6](\\.[0-9]+)?")) { args.add("--scale"); args.add(value); } break;
                case "renderer": break;                          // up to version 0.3.0; older tests still name it
                case "heavy-960": Os.setenv("WIIKIT_EASE", yes ? "1" : "0", true); break;
                case "cutscene-resolution": Os.setenv("WIIKIT_SCENESCALE", value.matches("[0-6](\\.[0-9]+)?") ? value : "0", true); break;
                case "language": if (value.matches("en|fr|es|de|it")) { args.add("--language"); args.add(value); } break;
                case "sound": if (value.equalsIgnoreCase("no")) args.add("--no-audio"); break;
                case "quit-after": if (value.matches("[0-9]+")) { args.add("--quit-after"); args.add(value); } break;
                case "pictures-every": if (value.matches("[1-9][0-9]*")) {
                    args.add("--dump"); args.add("shots"); args.add("--dump-every"); args.add(value); } break;
                default: android.util.Log.w("laststory", "settings: unknown: " + name);
            }
        }
    }

    /**
     * Before the game's library is loaded (it reads the environment as it
     * loads): folders, the last log kept, the environment. Returns the
     * arguments of the game's program.
     */
    static String told = "";                    // for a sign once the game is seen: about the graphics driver
    static String[] prepare(Context c, String test) throws Exception {
        File home = home(c), run = runDir(c, test), nand = new File(run, "nand");
        nand.mkdirs();
        new File(run, "shots").mkdirs();
        File log = new File(run, "log.txt"), before = new File(run, "log-previous.txt");
        if (log.exists()) { before.delete(); log.renameTo(before); }
        List<String> args = new ArrayList<>();
        String h = home.getPath() + "/";
        args.add(new File(Card.place(c), "game").getPath());
        Os.setenv("WIIKIT_SHADERCACHE", h + "shadercache", true);           // (the program would take the folder beside game/)
        for (String[] a : new String[][] {{"--nand", nand.getPath()}, {"--fonts", h + "fonts"}, {"--symbols", h + "symbols.tsv"},
                                          {"--shader-list", h + "portlist.txt"}, {"--keys", h + "keys.txt"}, {"--input", "pad"}}) {
            args.add(a[0]);
            args.add(a[1]);
        }
        args.add("--fullscreen");
        Os.setenv("WIIKIT_HOME", run.getPath(), true);
        Settings mine = Settings.of(c, test);
        if (!new File(home, "settings.txt").exists()) new Settings(new File(home, "settings.txt")).write();
        mine.apply(args);
        vulkan(c);
        told = Driver.prepare(c, mine);
        Settings.env("WIIKIT_WIDE", mine.yes("widescreen") ? wide(c) : "");
        String packs = Packs.prepare(c, mine);
        if (told.isEmpty()) told = packs;
        Slow.prepare(c, test, mine.yes("slowdown-recorder"));
        if (!test.isEmpty()) settings(new File(run, "settings.txt"), args);     // later ones win
        return args.toArray(new String[0]);
    }

    /** The screen's shape as the game's program takes it, "2340:1080"; "": hardly wider than 16:9 (below 1.95 the game's 448-line cameras, widened, look like its plain 16:9 ones). At most 2.4: beyond that nothing was looked at. */
    static String wide(Context c) {
        android.graphics.Rect r = c.getSystemService(android.view.WindowManager.class).getMaximumWindowMetrics().getBounds();
        int a = Math.max(r.width(), r.height()), b = Math.min(r.width(), r.height());
        return b <= 0 || a * 100L <= b * 195L ? "" : Math.min(a, b * 12 / 5) + ":" + b;
    }

    private Setup() {}
}
