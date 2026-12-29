package org.laststory.port;

import android.view.KeyEvent;
import android.view.MotionEvent;
import java.util.HashMap;
import java.util.Map;

/** The pause menu (Back). The game stands still behind it; what can change at once does. */
final class Menu extends Panel {
    boolean quit;                               // the answer
    boolean move;                               // the icons of the touch controller are to be moved; then this menu comes again
    private final GameActivity play;
    private final Settings set;

    Menu(GameActivity play, Settings set, boolean dark, int dimAfter, int offAfter, boolean moved) {
        super(play, dark, dimAfter, offAfter);
        this.play = play; this.set = set;
        if (set.get("face-buttons").equals("position")) { int k = yes; yes = no; no = k; }      // as in the game
        if (play.spots.running()) spot(); else { main(0); if (moved) touch(4); }
    }

    // ---- the first page
    private void main(int mark) {
        page("Paused", "While you play\n" + key("quicksave") + ": quick save\n" + key("quickload") + ": load the newest\n" + key("critical") + ": keep this moment\n\nVersion " + play.version(), this::dismiss);
        row("Go on", null, "Back to the game. Also: B, or Back.", by -> dismiss());
        row("Quick saves", null, "The last five, to go back to. Save: " + key("quicksave") + ". Load the newest: " + key("quickload") + ".", by -> quick(0));
        row("Critical moments", null, "Moments you marked with " + key("critical") + ". They stay until you delete them here.", by -> critical(0));
        choice("Buttons", "face-buttons", "Switch style: A is A and B is B, as printed. Xbox style: A and B change places, and X and Y. In this menu it counts from the next time.",
               "label", "Switch style", "position", "Xbox style");
        row("Edit buttons", null, "Choose what each button does. Also from there: back to how it was at first.", by -> buttons(0));
        choice("Pictures a second", "in-between", "60: the game draws 30, and a picture between each two is added, in play. 30: only the game's own, for a cooler Duo and a longer battery. The game's speed is the same, and cutscenes stay at 30.",
               "yes", "60", "no", "30");
        choice("Motion", "even-motion", "Only with 60 pictures. Shorter delay: what you press shows as early as possible; now and then a picture is skipped, a tiny jerk. More even: every picture is shown, but all of it a sixtieth of a second later.",
               "no", "Shorter delay", "yes", "More even");
        choice("Resolution in play", "resolution", "How finely the game is drawn. Higher is sharper, and more work for the graphics chip: if the game gets slow, take a lower one.",
               "1", "480p", "2", "960p", "2.25", "1080p");
        choice("In heavy moments", "heavy-960", "Only with 1080p and 60 pictures. 960p: while a fight is too much for the graphics chip, it is drawn a little less sharp and stays smooth; then 1080p again. Always 1080p: sharper, but some pictures are left out.",
               "yes", "960p", "no", "Always 1080p");
        choice("Resolution in cutscenes", "cutscene-resolution", "The same, for cutscenes only.",
               "0", "as in play", "1", "480p", "2", "960p", "2.25", "1080p");
        row("Picture effects", null, "Glow, colours, blur in the distance, light rays, shadows: as the game was made, or without.", by -> effects(0));
        row("Save a report", null, "For a glitch you just saw: keeps the pictures of the last ten seconds, the log, the settings and the place, for Claude to fetch. While playing: press both sticks in together.",
            by -> { play.report(); dismiss(); });
        choice("Small display", "small-display", "A small line at the top while you play: the game's speed (30 is full speed), new pictures a second, battery.", "no", "Off", "yes", "On");
        if (Below.screen(play) != null) choice("Bottom screen", "bottom-screen", "On: your party and the map are on the lower screen, and the top one is free of them. Off: everything is on the top screen. If you switch the lower screen off yourself, choose Off here too.", "no", "Off", "yes", "On");
        touchAt = rows.size();
        row("Touch controller", null, "A controller on the touch screen, for when there is no other: on or off, its sticks, its size, and where each icon is.", by -> touch(0));
        slowAt = rows.size();
        row("Slow places", null, "The app records slow places by itself while you play, for Claude to look at later: on or off, what it found, and the space used.", by -> slow(0));
        spotsAt = rows.size();
        row("Test spots", null, "Short places to play for Claude, who plays the same presses again later to test new versions. Your own game waits meanwhile.", by -> spots(0));
        row("Quit", null, "Closes the game. What was not saved in the game is lost.", by -> sure());
        mark(mark);
    }
    private void sure() {
        page("Quit?", "What was not saved in the game is lost.", () -> main(0));
        row("Go on playing", null, "", by -> dismiss());
        row("Quit", null, "", by -> { quit = true; dismiss(); });
        mark(0);
    }

    // ---- the picture's effects (tls.cpp's Look)
    private static final int EFFECTS = 10;      // its row on the first page
    private void effects(int mark) {
        page("Picture effects", "As it is at first, everything is as the game was made. Changes show when you go back to the game.", () -> main(EFFECTS));
        choice("Glow", "glow", "Bright places shine a little over their edges.", "yes", "On", "no", "Off");
        choice("Colours of a place", "colour-grading", "The game tints each place: a cold forest, a warm town. Off: plain colours.", "yes", "On", "no", "Off");
        choice("Blur in the distance", "depth-blur", "In some places what is far away, or very near, is drawn unsharp.", "yes", "On", "no", "Off");
        choice("Light rays", "light-rays", "In some places rays of light fall into the picture.", "yes", "On", "no", "Off");
        choice("Shadows of characters", "shadows", "Simple: as the game was made. Detailed: the shadow on the ground is that of the whole figure. A little more work.", "simple", "Simple", "detailed", "Detailed");
        row("All as the game was made", null, "", by -> {
            for (String k : new String[] {"glow", "colour-grading", "depth-blur", "light-rays", "shadows"}) change(k, Settings.one(k).values[0]);
            effects(5);
        });
        row("Back", null, "", by -> main(EFFECTS));
        mark(mark);
    }

    // ---- quick saves and critical moments, two separate lists
    private String key(String act) { return Buttons.words(table().get(act), xbox()); }
    private Row entry(java.io.File f, String name, String more, Do act) {
        Row r = row(name, null, more, act);
        r.value.setText(Saves.info(f, "place"));
        picture(r, Saves.picture(f));
        return r;
    }
    private void quick(int mark) {
        page("Quick saves", "Choose one to go back to it. The game's own saves stay as they are.", () -> main(1));
        java.util.List<java.io.File> l = play.saves.quick();
        java.io.File before = play.saves.before();
        for (int i = 0; i < l.size(); ++i) { final int me = i; java.io.File f = l.get(i); entry(f, Saves.title(f), i == 0 ? "The newest." : "", by -> load(f, () -> quick(me))); }
        if (before != null) { final int me = rows.size(); entry(before, "Before the last load\n" + Saves.title(before), "What was there when you last loaded: for a wrong press.", by -> load(before, () -> quick(me))); }
        if (rows.isEmpty()) note("None yet. While playing: " + key("quicksave") + ".");
        row("Back", null, "", by -> main(1));
        mark(mark);
    }
    private void critical(int mark) {
        java.util.List<java.io.File> l = play.saves.critical();
        page("Critical moments", l.size() + " kept. Never replaced or deleted by themselves.", () -> main(2));
        for (int i = 0; i < l.size(); ++i) {
            final int me = i; java.io.File f = l.get(i);
            entry(f, GameActivity.number(f) + ".  " + Saves.title(f), Saves.info(f, "no state").isEmpty() ? "" : "A report only, it cannot be loaded: " + Saves.info(f, "no state") + ".", by -> moment(f, me));
        }
        if (rows.isEmpty()) note("None yet. While playing: " + key("critical") + ".");
        row("Back", null, "", by -> main(2));
        mark(mark);
    }
    private void moment(java.io.File f, int row) {
        page("Critical moment " + GameActivity.number(f), Saves.title(f) + ", " + Saves.info(f, "place") + ", version " + Saves.info(f, "version") + ". With it are kept: the pictures before it, the log, the settings and a copy of the game's own saves.", () -> critical(row));
        row("Back to the list", null, "", by -> critical(row));
        if (Saves.state(f).exists()) row("Load it", null, "Asks once more.", by -> load(f, () -> moment(f, row)));
        if (Saves.state(f).exists()) row("Turn it into a test spot", null, "A copy goes into the list of test spots. The moment itself stays as it is.", by -> { new Thread(() -> play.spots.fromCritical(f)).start(); critical(row); });
        row("Delete it", null, "Asks once more.", by -> {
            page("Delete moment " + GameActivity.number(f) + "?", "It is gone for good then.", () -> moment(f, row));
            row("Keep it", null, "", b -> moment(f, row));
            row("Delete it for good", null, "", b -> { play.sign(play.saves.delete(f) ? "Deleted." : "It could not be deleted."); critical(0); });
            mark(0);
        });
        mark(0);
    }
    private void load(java.io.File f, Runnable goBack) {
        if (GameActivity.snapInfo(Saves.state(f).getPath()).isEmpty()) {
            page("It cannot be loaded", "The file is damaged, or was made by a version that keeps them differently.", goBack);
            row("Back", null, "", by -> goBack.run());
            mark(0);
            return;
        }
        page("Load this one?", Saves.title(f) + ". The game goes back to that moment. What is now is kept as \"Before the last load\".", goBack);
        row("No, back", null, "", by -> goBack.run());
        row("Yes, load it", null, "", by -> { dismiss(); new Thread(() -> play.saves.load(f)).start(); });
        mark(0);
    }

    // ---- the controller on the touch screen (TouchPad)
    private void touch(int mark) {
        page("Touch controller", "The icons show what a button does. ZL aims: hold it, aim with the left stick, and slide down to A to shoot.\n\nThe wheel at the top opens this menu. The eye beside it hides all the icons, and shows them again.", () -> main(touchAt));
        choice("Show it", "touch-controller", "At all times: also while you play with a controller. Until a controller is used: it goes when you press a button there, and the eye brings it back. Off: nothing of it is there, not even the eye.", "always", "At all times", "auto", "Until a controller is used", "off", "Off");
        choice("Sticks", "touch-sticks", "When you slide: nothing is to be seen until a finger slides, on the left half for walking, on the right half for the camera. Always there: both stay on the screen, in their places.", "slide", "When you slide", "always", "Always there");
        choice("Size of all", "touch-size", "How large the icons are, all together. One by one: Move and resize.", "0.85", "Small", "1", "Normal", "1.15", "Large");
        choice("Vibration", "touch-vibration", "A light tick when you press one of the icons. Android's own setting for vibration on touch must be on too.", "yes", "Light", "no", "Off");
        choice("How clear", "touch-strength", "Faint: more of the game is seen through it.", "0.6", "Faint", "1", "Normal", "1.4", "Strong");
        row("Move and resize", null, "Drag each icon to where you want it, or tap it and make it smaller or larger. With Sticks on Always there, the sticks too.", by -> { move = true; dismiss(); });
        row("All icons as at first", null, "Their places and their own sizes.", by -> { change("touch-places", "standard"); play.sign("The icons are as they were at first."); });
        row("Back", null, "", by -> main(touchAt));
        mark(mark);
    }

    // ---- test spots
    private int touchAt, slowAt, spotsAt;                // their rows on the first page
    private void spot() {
        page("Test spot", "The test waits. Your own moment is kept, and your saves are not touched.", this::dismiss);
        row("Go on with the test", null, "", by -> dismiss());
        row("Stop the test", null, "Back to your own moment. What was recorded so far is kept.", by -> { play.spots.stop(); dismiss(); });
        mark(0);
    }
    private void spots(int mark) {
        java.io.File left = play.spots.left();
        page("Test spots", "Choose one and play it. Your present moment is kept first and comes back by itself; nothing is saved into your own saves.", () -> main(spotsAt));
        if (left != null) {
            row("Go back to your own moment", null, "From " + Saves.title(left) + ", when the game was closed during a test.", by -> { dismiss(); play.spots.goBackTo(); });
            row("Let that moment go", null, "Asks once more.", by -> {
                page("Let it go?", "Your moment from " + Saves.title(left) + " is gone for good then. Your saves stay.", () -> spots(1));
                row("Keep it", null, "", b -> spots(1));
                row("Let it go", null, "", b -> { play.spots.forget(); spots(0); });
                mark(0);
            });
        } else for (java.io.File f : play.spots.all()) {
            final int me = rows.size(), n = play.spots.times(f);
            Row r = row(Spots.name(f), null, Spots.what(f) + " " + Spots.takes(f), by -> spotOne(f, me));
            r.value.setText(n == 0 ? "" : n == 1 ? "played once" : "played " + n + " times");
            picture(r, Saves.picture(f));
        }
        if (rows.isEmpty()) note("None yet. Claude puts them here. You can also make one: Critical moments, choose one, Turn it into a test spot.");
        row("Back", null, "", by -> main(spotsAt));
        mark(mark);
    }
    private void spotOne(java.io.File f, int row) {
        page(Spots.name(f), Spots.what(f) + " " + Spots.takes(f) + " It ends by itself, after three minutes at most. To stop sooner: \"Stop test\" on the screen, or this menu.", () -> spots(row));
        row("Start", null, "Counts down 3, 2, 1.", by -> { dismiss(); new Thread(() -> play.spots.start(f)).start(); });
        row("Not now", null, "", by -> spots(row));
        if (Spots.yours(f) || Spots.slowPlace(f)) row("Take it off the list", null, "The moment or slow place it came from stays.", by -> { play.spots.takeOff(f); spots(0); });
        mark(0);
    }

    // ---- slow places
    private void slow(int mark) {
        page("Slow places", play.slow.where(), () -> main(slowAt));
        choice("Record slow places", "slowdown-recorder", "On: when the game gets slow, the figures, your presses, some pictures and a start moment are kept. Your own saves are never touched.", "yes", "On", "no", "Off");
        java.util.List<java.io.File> l = play.slow.all();
        for (int i = 0; i < l.size(); ++i) {
            final int me = i + 1; java.io.File f = l.get(i);
            Row r = row(Saves.title(f), null, how(f), by -> slowOne(f, me));
            r.value.setText(Saves.info(f, "place") + (Slow.spot(f) ? "  (test spot)" : Slow.kept(f) ? "  (kept)" : ""));
        }
        if (l.isEmpty()) note("None yet.");
        row("Back", null, "", by -> main(slowAt));
        mark(mark);
    }
    /** How bad, in words. */
    private String how(java.io.File f) {
        String kind = Saves.info(f, "kind");
        if (kind.equals("crash")) return "The game ended by itself: " + Saves.info(f, "why") + ".";
        if (kind.equals("freeze")) return "The game stood still.";
        int n = play.slow.times(f);
        return "Slowest: " + Saves.info(f, "worst") + " of 30. Slow for " + Saves.info(f, "under-29") + " s; longest wait for a frame " + Saves.info(f, "longest-frame") + " ms. " + (n == 1 ? "Once here." : n + " times here.");
    }
    private void slowOne(java.io.File f, int row) {
        page(Saves.title(f), Saves.info(f, "place") + ", version " + Saves.info(f, "version") + ", " + Slow.mb(Slow.size(f)) + ". " + how(f), () -> slow(row));
        row("Back to the list", null, "", by -> slow(row));
        boolean keep = Slow.kept(f), spot = Slow.spot(f);
        if (!spot) row(keep ? "Do not keep it for good" : "Keep it for good", null, keep ? "It may then go when room is needed." : "It never goes by itself then.", by -> { play.slow.keep(f, !keep); slowOne(f, row); });
        if (Saves.state(f).exists()) row(spot ? "No test spot any more" : "Turn it into a test spot", null, "It is then in the list of test spots, to be played for a test, and is kept until you take it off.", by -> { play.slow.spot(f, !spot); slowOne(f, row); });
        row("Delete it", null, "Asks once more.", by -> {
            page("Delete it?", "It is gone for good then. Your own saves are not touched.", () -> slowOne(f, row));
            row("Keep it", null, "", b -> slowOne(f, row));
            row("Delete it for good", null, "", b -> { play.sign(play.slow.delete(f) ? "Deleted." : "It could not be deleted."); slow(0); });
            mark(0);
        });
        mark(0);
    }

    // ---- Edit buttons
    private boolean xbox() { return set.get("face-buttons").equals("position"); }
    private Map<String, String> table() { return Buttons.read(set.get("buttons")); }

    private void buttons(int mark) {
        waiting = null;
        page("Edit buttons", "Choose an action, then press the button for it.", () -> main(4));
        row("Reset to default", null, "All buttons as they were at first.", by -> { change("buttons", Buttons.STANDARD); play.sign("The buttons are as they were at first."); buttons(0); });
        Map<String, String> m = table();
        for (Buttons.Act a : Buttons.ACTS) {
            StringBuilder also = new StringBuilder();
            for (Buttons.Act o : Buttons.others(m, a, m.get(a.key))) also.append(also.length() > 0 ? ", " : "").append(o.name);
            final int me = rows.size();
            Row r = row(a.name, null, also.length() > 0 ? "Used twice: this button also does: " + also + "." : a.own ? "An action of the port, not of the game." : "", by -> ask(a, me));
            r.value.setText((also.length() > 0 ? "(twice)  " : "") + Buttons.words(m.get(a.key), xbox()));
        }
        mark(mark);
    }

    private Buttons.Act waiting;                // the action whose button is waited for
    private int waitingRow;
    private final java.util.LinkedHashSet<String> pressed = new java.util.LinkedHashSet<>(), held = new java.util.LinkedHashSet<>();
    private boolean armed;                      // the press that opened the page is over
    private void ask(Buttons.Act a, int row) {
        page(a.name, a.own ? "Press the button, or hold two or three together and let go." : "Press the button.", () -> buttons(row));
        note("Now: " + Buttons.words(table().get(a.key), xbox()));
        row("Leave it as it is", null, "By touch, or by Android's Back.", by -> buttons(row));
        mark(0);
        waiting = a; waitingRow = row; pressed.clear(); held.clear(); armed = false;
        getWindow().getDecorView().postDelayed(() -> armed = true, 250);
    }
    private boolean took(String b, boolean down) {
        if (!armed) return true;
        if (down) { held.add(b); pressed.add(b); return true; }
        held.remove(b);
        if (!pressed.isEmpty() && held.isEmpty()) {
            StringBuilder s = new StringBuilder();
            for (String x : pressed) { if (!waiting.own) s.setLength(0); s.append(s.length() > 0 ? "+" : "").append(Buttons.swapped(x, xbox())); }
            chosen(waiting, s.toString(), waitingRow);
        }
        return true;
    }
    @Override protected boolean caught(KeyEvent e) {
        if (waiting == null) return false;
        String b = Buttons.of(e);
        if (b.isEmpty()) return false;            // Back, or a key that is no button
        if (e.getRepeatCount() == 0) took(b, e.getAction() == KeyEvent.ACTION_DOWN);
        return true;
    }
    private final java.util.HashSet<String> axes = new java.util.HashSet<>();
    @Override protected boolean caught(MotionEvent e) {
        java.util.List<String> now = Buttons.of(e);
        if (waiting == null) { axes.clear(); axes.addAll(now); return false; }
        for (String b : now) if (axes.add(b)) took(b, true);
        for (String b : axes.toArray(new String[0])) if (!now.contains(b)) { axes.remove(b); if (waiting != null) took(b, false); }
        return true;
    }
    private void chosen(Buttons.Act a, String b, int row) {
        waiting = null;
        Map<String, String> m = table();
        java.util.List<Buttons.Act> others = Buttons.others(m, a, b);
        if (b.split("\\+").length > 3) { play.sign("At most three buttons together."); buttons(row); return; }
        if (others.isEmpty() || b.equals(m.get(a.key))) {
            m.put(a.key, b);
            change("buttons", Buttons.text(m));
            if (a.own && !b.equals("l3+r3")) gameToo(a, b, m);
            buttons(row);
            return;
        }
        StringBuilder names = new StringBuilder();
        for (Buttons.Act o : others) names.append(names.length() > 0 ? ", " : "").append(o.name);
        String was = m.get(a.key);
        page("Used twice", Buttons.words(b, xbox()) + " already does: " + names + ".", () -> buttons(row));
        if (others.size() == 1 && (!was.contains("+") || others.get(0).own))
            row("Swap the two", null, others.get(0).name + " then gets " + Buttons.words(was, xbox()) + ".", by -> { m.put(a.key, b); m.put(others.get(0).key, was); change("buttons", Buttons.text(m)); buttons(row); });
        row("Use it for both", null, "Every press then does both.", by -> { m.put(a.key, b); change("buttons", Buttons.text(m)); buttons(row); });
        row("Leave it as it was", null, "", by -> buttons(row));
        mark(0);
    }
    /** A combination of buttons the game uses: it sees the first one before the second is there. */
    private void gameToo(Buttons.Act a, String b, Map<String, String> m) {
        for (String x : b.split("\\+")) for (Buttons.Act o : Buttons.ACTS)
            if (!o.own && m.get(o.key).equals(x) && b.contains("+")) { play.sign("Note: pressing " + Buttons.words(x, xbox()) + " first also does \"" + o.name + "\" in the game."); return; }
    }

    // ---- rows for settings
    /** pairs: value, its name, ... */
    private Row choice(String name, String key, String more, String... pairs) {
        Map<String, String> names = new HashMap<>();
        for (int i = 0; i < pairs.length; i += 2) names.put(pairs[i], pairs[i + 1]);
        final Row[] r = {null};
        r[0] = row(name, names.getOrDefault(set.get(key), set.get(key)), more, by -> {
            int n = pairs.length / 2, now = 0;
            for (int i = 0; i < n; ++i) if (pairs[2 * i].equals(set.get(key))) now = i;
            String v = pairs[2 * Math.floorMod(now + by, n)];
            change(key, v);
            value(r[0], names.get(v));
        });
        return r[0];
    }
    private void change(String key, String v) {
        boolean kept = set.set(key, v);
        android.util.Log.i("laststory", "menu: " + key + " = " + v + (kept ? "" : " (not written)"));
        if (!kept) play.sign("The setting could not be saved: it lasts until the game is closed.");
        if (key.equals("small-display")) play.display(); else if (key.equals("bottom-screen")) play.below.look(); else if (key.startsWith("touch-")) play.touchLook(); else GameActivity.option(key, v);
    }
}
