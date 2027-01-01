package org.laststory.port;

import android.content.Context;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * A graphics driver of the player's own, for Adreno chips: a .zip as the emulators take it (meta.json and the driver, an .so file), unpacked into
 * the app's inner storage, files/driver/chosen; Android loads programs from nowhere else. Used from the next start on (setting "graphics-driver").
 * A start with it leaves a mark that goes once it has drawn for a while (video.cpp, driver_well); one that finds the mark takes the device's own again.
 */
final class Driver {
    private static final long MOST = 200L << 20;              // unpacked; the largest known has under 20 MB
    static final int FILE = 7;                                 // the file page's number
    /** What went wrong, in words of the menu (Words). */
    static final class Wrong extends Exception { Wrong(String english) { super(english); } }

    /** Only these chips can have another driver; on others nothing of this is shown. */
    static boolean can() { return new File("/dev/kgsl-3d0").exists(); }
    private static File home(Context c) { return new File(c.getFilesDir(), "driver"); }
    private static File chosen(Context c) { return new File(home(c), "chosen"); }
    private static File mark(Context c) { return new File(home(c), "starting.txt"); }
    private static File trouble(Context c) { return new File(home(c), "no-start.txt"); }
    private static String line(File f, int n) {
        if (f.exists()) try (InputStream in = new java.io.FileInputStream(f)) { java.util.List<String> l = Setup.lines(in); return n < l.size() ? l.get(n) : ""; } catch (IOException e) { android.util.Log.w("laststory", "driver: " + e); }
        return "";
    }
    /** The name of the one that is here; "": none. */
    static String name(Context c) { return line(new File(chosen(c), "driver.txt"), 1); }
    private static File library(Context c) { String l = line(new File(chosen(c), "driver.txt"), 0); File f = new File(chosen(c), l); return l.isEmpty() || !f.exists() ? null : f; }

    private static void clear(File dir) { File[] all = dir.listFiles(); if (all != null) for (File f : all) f.delete(); dir.delete(); }

    /** Takes the .zip over in place of the one before; that one stays if this is none. Returns its name. */
    static String take(Context c, InputStream zip) throws Wrong {
        final File part = new File(home(c), "new"), to = chosen(c);
        clear(part);
        part.mkdirs();
        try {
            String about = null;
            java.util.List<String> libraries = new java.util.ArrayList<>();
            long all = 0;
            try (ZipInputStream in = new ZipInputStream(zip)) {
                int n = 0;
                for (ZipEntry e; (e = in.getNextEntry()) != null;) {
                    if (++n > 200) throw new Wrong("This file is not a graphics driver.");
                    String name = e.getName().substring(e.getName().lastIndexOf('/') + 1);          // never a path of its own
                    boolean so = name.matches("[A-Za-z0-9_][A-Za-z0-9._-]{0,100}\\.so"), meta = name.equals("meta.json");
                    if (!so && !meta) continue;
                    ByteArrayOutputStream text = new ByteArrayOutputStream();
                    try (java.io.OutputStream out = so ? new FileOutputStream(new File(part, name)) : text) {
                        byte[] b = new byte[65536];
                        for (int k; (k = in.read(b)) > 0;) {
                            if ((all += k) > MOST || (meta && text.size() > 65536)) throw new Wrong("This file is not a graphics driver.");
                            out.write(b, 0, k);
                        }
                    }
                    if (so) libraries.add(name); else if (about == null) about = new String(text.toByteArray(), java.nio.charset.StandardCharsets.UTF_8);
                }
            }
            String library = libraries.size() == 1 ? libraries.get(0) : "", name = "";
            if (about != null) try {
                org.json.JSONObject o = new org.json.JSONObject(about);
                library = o.optString("libraryName", library);
                name = o.optString("name", "").replaceAll("[^\\x20-\\x7E]", " ").trim();
                if (o.optInt("minApi", 0) > android.os.Build.VERSION.SDK_INT) throw new Wrong("This driver needs a newer version of Android.");
            } catch (org.json.JSONException e) { throw new Wrong("This file is not a graphics driver."); }
            if (!libraries.contains(library) || !program(new File(part, library))) throw new Wrong("This file is not a graphics driver.");
            if (name.isEmpty()) name = library;
            if (name.length() > 40) name = name.substring(0, 39).trim() + "...";
            Setup.write(new File(part, "driver.txt"), library + "\n" + name + "\n");
            clear(to);
            if (!part.renameTo(to)) throw new IOException("not renamed");
            mark(c).delete();
            android.util.Log.i("laststory", "driver: taken: " + name + ", " + library);
            return name;
        } catch (IOException | IllegalArgumentException e) {                                        // (a name in the zip that is no text)
            android.util.Log.w("laststory", "driver: " + e);
            throw new Wrong(e instanceof java.util.zip.ZipException || e instanceof IllegalArgumentException ? "This file is not a graphics driver." : "The file could not be read.");
        } finally { clear(part); }
    }
    /** A library for this kind of processor. */
    private static boolean program(File f) throws IOException {
        byte[] h = new byte[20];
        try (java.io.DataInputStream in = new java.io.DataInputStream(new java.io.FileInputStream(f))) { in.readFully(h); } catch (java.io.EOFException e) { return false; }
        return h[0] == 0x7f && h[1] == 'E' && h[2] == 'L' && h[3] == 'F' && h[4] == 2 && h[16] == 3 && (h[18] & 0xff) == 0xb7;
    }

    /** Before the game's library is loaded: the chosen driver, unless the last start with it did not get far. Returns what to tell the player, or "". */
    static String prepare(Context c, Settings s) {
        trouble(c).delete();
        for (String n : new String[] {"WIIKIT_DRIVER", "WIIKIT_DRIVER_MARK"}) Settings.env(n, "");
        if (!s.get("graphics-driver").equals("chosen")) return "";
        File f = can() ? library(c) : null;
        if (f == null) { s.set("graphics-driver", "device"); return ""; }
        if (mark(c).exists()) {
            mark(c).delete();
            s.set("graphics-driver", "device");
            android.util.Log.w("laststory", "driver: the last start with " + name(c) + " did not get far: the device's own again");
            return "The game did not run with the chosen graphics driver. It uses the device's own again.";
        }
        Setup.write(mark(c), "1\n");
        android.content.pm.ApplicationInfo a = c.getApplicationInfo();
        String hooks = new File(a.nativeLibraryDir, "libmain_hook.so").exists() ? a.nativeLibraryDir : a.sourceDir + "!/lib/arm64-v8a";      // unpacked, or inside the app
        Settings.env("WIIKIT_DRIVER_HOOKS", hooks + "/");
        Settings.env("WIIKIT_DRIVER_MARK", mark(c).getPath());
        Settings.env("WIIKIT_DRIVER", f.getPath());
        if (android.system.Os.getenv("TU_DEBUG") == null) Settings.env("TU_DEBUG", "sysmem");         // Turnip without tiles: in heavy fights a sixth faster here, as fast as the device's own (Pocket 6, 1 Jan 2027); others do not read it
        return "";
    }
    /** It did not open; the game runs with the device's own. */
    static void off(Context c, Settings s) { mark(c).delete(); s.set("graphics-driver", "device"); }

    // ---- a device whose own driver does not do: the menu is never seen, so the start page offers it
    static void noStart(Context c, String why) { home(c).mkdirs(); Setup.write(trouble(c), why.replace('\n', ' ') + "\n"); }
    /** Why the last start, or the last two, showed no picture; "": all is well. */
    static String noStart(Context c) {
        if (!can()) return "";
        if (trouble(c).exists()) return "The game's graphics did not start last time (" + line(trouble(c), 0) + ").";
        return line(Setup.vulkanMark(c), 0).trim().matches("[2-9]|[1-9][0-9]+") ? "The last starts of the game ended before its picture was seen." : "";
    }

    private Driver() {}
}