package org.laststory.port;

import android.content.Context;
import android.system.Os;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * The player's settings: settings.txt in the app's folder, one "name = value" a line. Only what is known and
 * makes sense is taken; anything else falls back to the default, so that a broken file never stops the game.
 * It is written anew as a whole (to a second file, then renamed).
 */
final class Settings {
    /** One setting: its values, the first being the default. */
    static class One {
        final String name, about;
        final String[] values;
        One(String name, String about, String... values) { this.name = name; this.about = about; this.values = values; }
        boolean takes(String v) { for (String x : values) if (x.equals(v)) return true; return false; }
    }

    /** The buttons: any table that makes sense. */
    private static final One BUTTONS = new One("buttons", "what each button does, by the menu's Button Mapping", Buttons.STANDARD) {
        @Override boolean takes(String v) { return Buttons.valid(v); }
    };

    static final One[] ALL = {
        BUTTONS,
        new One("face-buttons", "the buttons A B X Y: label (Switch style: A is A, as printed) or position (Xbox style: A and B, X and Y swapped)", "label", "position"),
        new One("in-between", "in-between pictures, up to 60 a second in play; the game's own speed stays 30 (yes, no)", "yes", "no"),
        new One("cutscenes-60", "the same in cutscenes; as the game was made, they stay at 30 (no, yes)", "no", "yes"),
        new One("even-motion", "more even motion, for a sixtieth of a second more delay (no, yes)", "no", "yes"),
        new One("resolution", "resolution in play: 640 x 528 times this (1: 480p, 2: 960p, 2.25: 1080p, 3: 1440p)", "2.25", "3", "2", "1"),
        new One("heavy-960", "play drawn at 960p while a place is too heavy for the graphics chip, so that it stays smooth; for 1080p and 1440p (yes, no)", "yes", "no"),
        new One("cutscene-resolution", "another one for cutscenes (0: the same)", "0", "1", "2", "2.25", "3"),
        new One("glow", "bright places shine over their edges, as the game was made (yes, no)", "yes", "no"),
        new One("colour-grading", "each place's own tint, as the game was made (yes, no)", "yes", "no"),
        new One("depth-blur", "blur in the distance where the game has it (yes, no)", "yes", "no"),
        new One("light-rays", "rays of light where the game has them (yes, no)", "yes", "no"),
        new One("shadows", "the characters' shadows on the ground: simple, as the game was made, or detailed", "simple", "detailed"),
        new One("between-reuse", "saves power: an in-between picture takes the shadows and the glow of the picture before it; in fast movement they are half a step off (yes, no)", "yes", "no"),
        new One("small-effects", "saves power: glow and blur are worked out at the console's own size (yes, no)", "yes", "no"),
        new One("pixel-shift", "against wear of the OLED screen: the picture moves by a pixel or two every three minutes (no, yes)", "no", "yes"),
        new One("small-display", "a small line at the top: the game's speed, new pictures a second, battery (no, yes)", "no", "yes"),
        new One("bottom-screen", "on a device with two screens: the party and the map on the lower one, and no longer on the top one (no, yes)", "no", "yes"),
        new One("touch-controller", "a controller on the touch screen: always, auto (until a button of another controller is pressed), off", ownButtons() ? new String[] {"off", "auto", "always"} : new String[] {"auto", "always", "off"}),
        new One("touch-sticks", "its two sticks: slide (they appear under a sliding finger) or always (to be seen all the time)", "slide", "always"),
        new One("touch-dpad", "the whole D-pad, all four directions, all the time (no: only up, and left and right while aiming; yes)", "no", "yes"),
        new One("touch-size", "how large its icons are, all together", "1", "0.85", "1.15"),
        new One("touch-strength", "how clearly it is seen", "1", "0.6", "1.4"),
        new One("touch-vibration", "a light vibration when one of its buttons is pressed: yes or no (Android's own setting for touch vibration must be on too)", ownButtons() ? "no" : "yes", ownButtons() ? "yes" : "no"),
        new One("touch-places", "where its icons are and how large each is, by the menu's Edit Layout", "standard") { @Override boolean takes(String v) { return TouchPad.valid(v); } },
        new One("gyro", "aiming by moving the device, only while the game shows its crosshair (yes, no)", "yes", "no"),
        new One("gyro-side", "how far the crosshair goes to the side when the device is turned (1: as far as the device)", "1", "0", "0.5", "1.5", "2", "3"),
        new One("gyro-up", "the same up and down, when it is tilted", "1", "0", "0.5", "1.5", "2", "3"),
        new One("gyro-side-way", "to the side: normal or reversed", "normal", "reversed"),
        new One("gyro-up-way", "up and down: normal or reversed", "normal", "reversed"),
        new One("true-60", "still being tested: the game itself runs 60 steps a second in play (no, yes, room: only where the device keeps up)", "no", "yes", "room"),
        new One("slowdown-recorder", "records slow places by itself while you play, for Claude to look at later (yes, no)", "yes", "no"),
        new One("gentle-build", "the app that builds the game on the device: fewer pieces at a time, for less heat; it takes longer (no, yes)", "no", "yes"),
        new One("widescreen", "on a screen wider than 16:9 the game shows more at the sides; still being tested (no, yes; after a restart)", "no", "yes"),
        new One("game-files", "where the game's own files are to lie: device or card (the SD card); they are moved at the next start", "device", "card"),
        new One("language", "en, fr, es, de, it (after a restart)", "en", "fr", "es", "de", "it"),
        new One("voices", "the voices: english, or japanese, once the undub patch was added in the menu (after a restart)", "english", "japanese"),
        new One("hd-textures", "the textures of the pack that was added in the menu, in place of the game's own (no, yes; after a restart)", "no", "yes"),
        new One("graphics-driver", "the graphics driver: device (its own) or chosen (the file taken over in the menu; Snapdragon only; after a restart)", "device", "chosen"),
        new One("sound", "sound (yes, no; after a restart)", "yes", "no"),
    };
    /** A handheld with buttons of its own: there the touch controller is off at first. */
    private static boolean ownButtons() {
        return (android.os.Build.MANUFACTURER + " " + android.os.Build.BRAND + " " + android.os.Build.MODEL).toLowerCase(java.util.Locale.ROOT).matches(".*(retroid|moorechip|\\bayn\\b|\\bodin|ayaneo|anbernic|\\bgpd\\b).*");
    }
    static One one(String name) { for (One o : ALL) if (o.name.equals(name)) return o; return null; }

    private final File file;
    private final Map<String, String> chosen = new LinkedHashMap<>();   // only what is known and allowed
    private final List<String> environment = new ArrayList<>();         // NAME=value lines, kept as they are
    private final List<String> newer = new ArrayList<>();               // of a newer version, kept for it

    Settings(File file) { this.file = file; read(); }

    File file() { return file; }
    String get(String name) {
        String v = chosen.get(name);
        return v != null ? v : one(name) != null ? one(name).values[0] : "";
    }
    boolean yes(String name) { return get(name).equals("yes"); }

    private void read() {
        if (!file.exists()) return;
        boolean odd = false;
        try {
            if (file.length() > 65536) throw new Exception("too long");
            try (FileInputStream in = new FileInputStream(file)) {
                for (String l : Setup.lines(in)) {
                    l = l.trim();
                    if (l.isEmpty() || l.startsWith("#")) continue;
                    int eq = l.indexOf('=');
                    String name = eq < 1 ? "" : l.substring(0, eq).trim(), value = eq < 1 ? "" : l.substring(eq + 1).trim();
                    if (name.matches("[A-Z][A-Z0-9_]{1,60}") && value.matches("[\\x20-\\x7E]*")) { environment.add(name + "=" + value); continue; }
                    if (name.equals("renderer")) continue;                                       // up to version 0.3.0: Vulkan or OpenGL
                    One o = one(name);
                    if (o == null && name.matches("[a-z][a-z0-9-]{1,40}") && value.matches("[\\x20-\\x7E]*")) { newer.add(name + " = " + value); continue; }
                    if (name.endsWith("resolution") && value.equals("4")) value = "2.25";    // more than 1440p, up to version 0.2
                    if (o != null && !o.takes(value)) value = value.toLowerCase(java.util.Locale.ROOT);
                    if (o != null && o.takes(value)) chosen.put(name, value);
                    else { odd = true; android.util.Log.w("laststory", "settings: not taken: " + l.substring(0, Math.min(80, l.length()))); }
                }
            }
        } catch (Exception e) {
            odd = true;
            android.util.Log.w("laststory", "settings: " + e);
        }
        if (odd) {                                              // the odd one is kept beside it, and a whole one written
            try (FileInputStream in = new FileInputStream(file); FileOutputStream out = new FileOutputStream(new File(file.getPath().replace(".txt", "-broken.txt")))) {
                byte[] b = new byte[65536];
                int n = in.read(b);
                if (n > 0) out.write(b, 0, n);
            } catch (Exception e) { android.util.Log.w("laststory", "settings: " + e); }
            write();
        }
    }

    /** False if it could not be written (the change then lasts until the game is closed). */
    boolean set(String name, String value) {
        One o = one(name);
        if (o == null || !o.takes(value)) return false;
        chosen.put(name, value);
        return write();
    }

    boolean write() {
        StringBuilder s = new StringBuilder("# The Last Story (port): settings, also changed by the game's pause menu. Delete this file to get the first ones back.\n");
        for (One o : ALL) s.append("\n# ").append(o.about).append('\n').append(o.name).append(" = ").append(get(o.name)).append('\n');
        if (!environment.isEmpty() || !newer.isEmpty()) s.append('\n');
        for (String e : newer) s.append(e).append('\n');
        for (String e : environment) s.append(e).append('\n');
        File next = new File(file.getPath() + ".new");
        try (FileOutputStream out = new FileOutputStream(next)) {
            out.write(s.toString().getBytes(StandardCharsets.UTF_8));
            out.getFD().sync();
        } catch (Exception e) {
            android.util.Log.w("laststory", "settings: not written: " + e);
            next.delete();
            return false;
        }
        return next.renameTo(file);
    }

    /** As the game's program takes them at its start: environment and arguments. */
    void apply(List<String> args) {
        env("WIIKIT_KEEP", "1");                               // the last pictures, for a report
        env("LASTSTORY_BUTTONS", Buttons.text(Buttons.read(get("buttons"))));
        env("WIIKIT_FACE", get("face-buttons"));
        env("WIIKIT_INBETWEEN", yes("in-between") ? "1" : "0");
        env("TLS_60", yes("true-60") ? "1" : get("true-60").equals("room") ? "2" : "0");
        env("WIIKIT_IBSCENES", yes("cutscenes-60") ? "1" : "0");
        env("WIIKIT_IBHOLD", yes("even-motion") ? "1" : "0");
        env("WIIKIT_PIXELSHIFT", yes("pixel-shift") ? "1" : "0");
        env("WIIKIT_EASE", yes("heavy-960") ? "1" : "0");
        env("WIIKIT_SCENESCALE", get("cutscene-resolution"));
        StringBuilder look = new StringBuilder();                                            // the picture's effects that differ from the game's own look
        for (String k : new String[] {"glow", "colour-grading", "depth-blur", "light-rays", "shadows"}) if (!get(k).equals(one(k).values[0])) look.append(k).append(' ');
        env("LASTSTORY_LOOK", look.toString());
        env("WIIKIT_IBREUSE", yes("between-reuse") ? "3" : "0");                               // both: the user's word, 28 Dec 2026 (LESS_WORK.md)
        env("WIIKIT_SMALLFX", yes("small-effects") ? "3" : "0");
        env("WIIKIT_VULKAN", "1");                                                           // (an older program beside this one asks for it)
        args.add("--scale"); args.add(get("resolution"));
        args.add("--language"); args.add(get("language"));
        if (!yes("sound")) args.add("--no-audio");
        for (String e : environment) env(e.substring(0, e.indexOf('=')), e.substring(e.indexOf('=') + 1));
    }
    static void env(String name, String value) {
        try { Os.setenv(name, value, true); } catch (Exception e) { android.util.Log.w("laststory", name + ": " + e); }
    }

    /** The settings in use now: the player's; in a script's test the ones changed in its menu stay with the test. */
    static Settings of(Context c, String test) {
        File mine = new File(Setup.home(c), "settings.txt");
        if (test.isEmpty()) return new Settings(mine);
        File own = new File(Setup.runDir(c, test), "menu-settings.txt");
        if (!own.exists()) {
            new Settings(mine);                                 // (mends a broken one)
            try (FileInputStream in = new FileInputStream(mine); FileOutputStream out = new FileOutputStream(own)) {
                in.transferTo(out);
            } catch (Exception e) { /* none yet: the defaults */ }
        }
        Settings s = new Settings(own);
        try (FileInputStream in = new FileInputStream(new File(Setup.runDir(c, test), "settings.txt"))) {      // what the script chose for the touch controller
            for (String l : Setup.lines(in)) {
                int eq = l.indexOf('=');
                if (eq > 0 && l.startsWith("touch-")) s.set(l.substring(0, eq).trim(), l.substring(eq + 1).trim());
            }
        } catch (Exception e) { android.util.Log.w("laststory", "settings of the test: " + e); }
        return s;
    }
}
