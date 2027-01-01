package org.laststory.port;

import android.view.KeyEvent;
import android.view.MotionEvent;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * What each button does: the game's own actions, by the names of its controls page, and the port's. Kept as the game's
 * program reads it (video.cpp, "buttons"): "a=a y=y ... report=l3+r3", the action on the left, on the right a button by
 * what is printed on it, or several held together (only for the port's own).
 */
final class Buttons {
    static final class Act {
        final String key, name, standard;
        final boolean own;                      // the port's, not the game's
        Act(String key, String name, String standard, boolean own) { this.key = key; this.name = name; this.standard = standard; this.own = own; }
    }
    static final Act[] ACTS = {
        new Act("a", "Action, yes", "a", false), new Act("b", "Back, no", "b", false), new Act("y", "Dive", "y", false),
        new Act("x", "Main menu", "x", false), new Act("r", "Guard", "r1", false), new Act("zr", "Guard, second button", "r2", false),
        new Act("l", "Gathering", "l1", false), new Act("zl", "Reset camera, seek", "l2", false),
        new Act("up", "Command mode: up", "up", false), new Act("down", "Command mode: down", "down", false),
        new Act("left", "Command mode: left", "left", false), new Act("right", "Command mode: right", "right", false),
        new Act("plus", "The Wii's + button", "start", false), new Act("minus", "The Wii's \u2212 button", "select", false),
        new Act("quicksave", "Quick Save", "select+r1", true), new Act("quickload", "Quick Load", "select+l1", true),
        new Act("critical", "Critical Moment", "select+r2", true),
        new Act("report", "Save Report", "l3+r3", true),
    };
    private static final String[][] NAMES = {
        {"a", "A"}, {"b", "B"}, {"x", "X"}, {"y", "Y"}, {"l1", "L1"}, {"r1", "R1"}, {"l2", "L2"}, {"r2", "R2"}, {"l3", "left stick pressed"}, {"r3", "right stick pressed"},
        {"start", "Start"}, {"select", "Select"}, {"home", "Home"}, {"up", "up"}, {"down", "down"}, {"left", "left"}, {"right", "right"}};
    static final String STANDARD = text(new LinkedHashMap<>());

    static Act act(String key) { for (Act a : ACTS) if (a.key.equals(key)) return a; return null; }
    private static boolean button(String b) { for (String[] n : NAMES) if (n[0].equals(b)) return true; return false; }

    /** Every action's button; what is missing or makes no sense is the standard one. */
    static Map<String, String> read(String text) {
        Map<String, String> m = new LinkedHashMap<>();
        for (Act a : ACTS) m.put(a.key, a.standard);
        for (String one : text.split(" ")) {
            int q = one.indexOf('=');
            Act a = q < 1 ? null : act(one.substring(0, q));
            if (a != null && right(a, one.substring(q + 1))) m.put(a.key, one.substring(q + 1));
        }
        return m;
    }
    private static boolean right(Act a, String buttons) {
        String[] all = buttons.split("\\+", -1);
        if (all.length > (a.own ? 3 : 1)) return false;
        for (String b : all) if (!button(b)) return false;
        return true;
    }
    static boolean valid(String text) {
        for (String one : text.trim().split(" +")) {
            int q = one.indexOf('=');
            if (q < 1) return false;
            Act a = act(one.substring(0, q));
            if (a != null && !right(a, one.substring(q + 1))) return false;      // (an action of a newer version: left out)
        }
        return true;
    }
    static String text(Map<String, String> m) {
        StringBuilder s = new StringBuilder("home=home");
        for (Act a : ACTS) s.append(' ').append(a.key).append('=').append(m.getOrDefault(a.key, a.standard));
        return s.toString();
    }

    /** Xbox style: A and B, X and Y change places before the table is looked at. */
    static String swapped(String b, boolean xbox) {
        if (!xbox) return b;
        switch (b) { case "a": return "b"; case "b": return "a"; case "x": return "y"; case "y": return "x"; default: return b; }
    }
    /** The buttons in words, by what is printed on them. */
    static String words(String buttons, boolean xbox) {
        StringBuilder s = new StringBuilder();
        for (String b : buttons.split("\\+")) for (String[] n : NAMES) if (n[0].equals(swapped(b, xbox))) s.append(s.length() > 0 ? " + " : "").append(Character.isLowerCase(n[1].charAt(0)) ? Words.of(n[1]) : n[1]);      // (Start and Select are printed on them)
        return buttons.equals("l3+r3") ? Words.of("both sticks pressed") : s.toString();
    }

    /** The actions besides this one that use one of these buttons (a combination counts only against the same or a part of it). */
    static List<Act> others(Map<String, String> m, Act me, String buttons) {
        List<Act> all = new ArrayList<>();
        for (Act a : ACTS) if (a != me && m.get(a.key).equals(buttons)) all.add(a);
        return all;
    }

    static String of(KeyEvent e) {
        switch (e.getKeyCode()) {
            case KeyEvent.KEYCODE_BUTTON_A: return "a"; case KeyEvent.KEYCODE_BUTTON_B: return "b";
            case KeyEvent.KEYCODE_BUTTON_X: return "x"; case KeyEvent.KEYCODE_BUTTON_Y: return "y";
            case KeyEvent.KEYCODE_BUTTON_L1: return "l1"; case KeyEvent.KEYCODE_BUTTON_R1: return "r1";
            case KeyEvent.KEYCODE_BUTTON_L2: return "l2"; case KeyEvent.KEYCODE_BUTTON_R2: return "r2";
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return "l3"; case KeyEvent.KEYCODE_BUTTON_THUMBR: return "r3";
            case KeyEvent.KEYCODE_BUTTON_START: return "start"; case KeyEvent.KEYCODE_BUTTON_SELECT: return "select";
            case KeyEvent.KEYCODE_BUTTON_MODE: return "home";
            case KeyEvent.KEYCODE_DPAD_UP: return "up"; case KeyEvent.KEYCODE_DPAD_DOWN: return "down";
            case KeyEvent.KEYCODE_DPAD_LEFT: return "left"; case KeyEvent.KEYCODE_DPAD_RIGHT: return "right";
            default: return "";
        }
    }
    /** What the triggers and the cross say in a movement, as buttons. */
    static List<String> of(MotionEvent e) {
        List<String> all = new ArrayList<>();
        if (Math.max(e.getAxisValue(MotionEvent.AXIS_BRAKE), e.getAxisValue(MotionEvent.AXIS_LTRIGGER)) > 0.5f) all.add("l2");
        if (Math.max(e.getAxisValue(MotionEvent.AXIS_GAS), e.getAxisValue(MotionEvent.AXIS_RTRIGGER)) > 0.5f) all.add("r2");
        float x = e.getAxisValue(MotionEvent.AXIS_HAT_X), y = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
        if (y < -0.5f) all.add("up"); if (y > 0.5f) all.add("down"); if (x < -0.5f) all.add("left"); if (x > 0.5f) all.add("right");
        return all;
    }
    private Buttons() {}
}
