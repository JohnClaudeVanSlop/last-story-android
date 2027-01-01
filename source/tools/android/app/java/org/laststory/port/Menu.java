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
        if (play.spots.running()) spot(); else { main(0); if (moved) touch(5); }
    }

    // ---- the first page: names and order as in other games; everything else is one page further
    private static final int QUICK = 1, CONTROLS = 2, GRAPHICS = 3, LANGUAGE = 4;      // its rows
    private int testing = 5;                    // one further with the row for the SD card
    private static final String[] LANGUAGES = {"English", "Fran\u00e7ais", "Deutsch", "Espa\u00f1ol", "Italiano"};      // as Words.CODES
    private void main(int mark) {
        page("Paused", Words.of("While you play\n%1: quick save\n%2: quick load\n%3: critical moment\n\nVersion %4", key("quicksave"), key("quickload"), key("critical"), play.version()), this::dismiss);
        row("Resume", null, "Back to the game. Also: B, or Back.", by -> dismiss());
        row("Quick Saves", null, Words.of("Save this moment, or go back to one of the last five. Quick save: %1. Quick load: %2.", key("quicksave"), key("quickload")), by -> quick(0));
        row("Controls", null, "Button layout and mapping, touch controls, gyro aiming.", by -> controls(0));
        row("Graphics", null, "Frame rate, resolution, visual effects, performance overlay.", by -> graphics(0));
        final int now = java.util.Arrays.asList(Words.CODES).indexOf(set.get("language"));
        row("Language", LANGUAGES[now], "This menu changes at once, the game when you quit and start it again. Then load a save of the game's own: a quick save keeps the language it was made in.",
            by -> { change("language", Words.CODES[Math.floorMod(now + by, LANGUAGES.length)]); Words.use(set.get("language")); main(LANGUAGE); });
        testing = rows.size();
        if (play.card()) {
            ++testing;
            choice("Game Files", "game-files", "Where the game's own files (5 GB) are. They are moved when you quit and start the game again; that can take ten minutes or more. Your saves always stay on the device.",
                   "device", "Device", "card", "SD Card");
        }
        row("Test Options", null, "Critical moments, reports, slowdown recorder, test spots.", by -> testing(0));
        row("Quit Game", null, "Closes the game. Unsaved progress is lost.", by -> sure());
        mark(mark);
    }

    // ---- Controls
    private static final int MAPPING = 1, TOUCH = 2, GYRO = 3;
    private void controls(int mark) {
        page("Controls", "", () -> main(CONTROLS));
        choice("Button Layout", "face-buttons", "Nintendo: A is A and B is B, as printed. Xbox: A and B change places, and X and Y. In this menu it counts from the next time.",
               "label", "Nintendo", "position", "Xbox");
        row("Button Mapping", null, "Choose what each button does, or reset them all.", by -> buttons(0));
        row("Touch Controls", null, "A controller on the touch screen: on or off, sticks, size, opacity, and where each button is.", by -> touch(0));
        if (play.gyro.there()) row("Gyro Aiming", null, "Move the device to move the crosshair: on or off, sensitivity, and direction.", by -> gyro(0));
        row("Back", null, "", by -> main(CONTROLS));
        mark(mark);
    }

    // ---- Graphics
    private int effectsAt;
    private void graphics(int mark) {
        page("Graphics", "", () -> main(GRAPHICS));
        frameRate();
        choice("Resolution", "resolution", "The resolution while you play. Higher is sharper, but more work for the graphics chip: lower it if the game gets slow. 1440p is for a fast device.",
               "1", "480p", "2", "960p", "2.25", "1080p", "3", "1440p");
        choice("Dynamic Resolution", "heavy-960", "Only with 1080p or 1440p, and 60 FPS. On: drops to 960p while a fight is too much for the graphics chip, then goes back. Off: always the full resolution, but some frames may be skipped.",
               "no", "Off", "yes", "On");
        choice("Cutscene Resolution", "cutscene-resolution", "The resolution in cutscenes.",
               "0", "Same as Gameplay", "1", "480p", "2", "960p", "2.25", "1080p", "3", "1440p");
        choice("Frame Pacing", "even-motion", "Only with 60 FPS. Low latency: your presses show as early as possible, but a frame may be skipped now and then. Smooth: every frame is shown, one sixtieth of a second later.",
               "no", "Low Latency", "yes", "Smooth");
        effectsAt = rows.size();
        row("Visual Effects", null, "Bloom, colour grading, depth of field, light shafts and shadows.", by -> effects(0));
        choice("Performance Overlay", "small-display", "A small line at the top while you play: frames per second, the game's own frame rate, and battery.", "no", "Off", "yes", "On");
        if (Below.screen(play) != null) choice("Bottom Screen", "bottom-screen", "On: your party and the map are on the lower screen, and the top one is free of them. Off: everything is on the top screen. If you switch the lower screen off yourself, choose Off here too.", "no", "Off", "yes", "On");
        final int mine = rows.size();
        if (Driver.can()) row("Graphics Driver", set.get("graphics-driver").equals("chosen") ? "Own File" : "Device", "The driver the graphics chip works with. Leave it as it is if the game runs well.", by -> driver(mine, 0, ""));
        row("Back", null, "", by -> main(GRAPHICS));
        mark(mark);
    }
    /** What counts from the next start on; said: how taking a file over went. */
    private void driver(int from, int mark, String said) {
        final String name = Driver.name(play);
        final boolean own = set.get("graphics-driver").equals("chosen");
        page("Graphics Driver", said.isEmpty() ? "For Snapdragon devices where the game is slow or looks wrong. No driver comes with this app.\n\nA change counts when you start the game again. If it does not run, the device's own driver comes back." : said, () -> graphics(from));
        row("Device", own ? "" : "In Use", "The driver this device came with.", by -> { change("graphics-driver", "device"); driver(from, 0, ""); });
        if (!name.isEmpty()) row(name, own ? "In Use" : "", "The driver you chose.", by -> { change("graphics-driver", "chosen"); driver(from, 1, ""); });
        row("Choose a File", null, "A driver is a .zip file, as emulators use them (Turnip, for instance). It takes the place of the one chosen before.", by -> play.chooseDriver(wrong ->
            driver(from, wrong.isEmpty() ? 1 : 0, wrong.isEmpty() ? "The driver is here. Quit the game and start it again to use it." : wrong)));
        row("Back", null, "", by -> graphics(from));
        mark(mark);
    }
    /** One row over two settings: in-between (pictures added between the game's 30) and, in a program that can, true-60 (the game itself at 60). */
    private void frameRate() {
        final boolean can = android.system.Os.getenv("TLS_HAS60") != null;
        final String[] names = can ? new String[] {"30 FPS", "60 FPS Interpolated", "60 FPS Adaptive", "60 FPS Native"} : new String[] {"30 FPS", "60 FPS"};
        final Row[] r = {null};
        r[0] = row("Frame Rate", names[rate(can)], can
            ? "Interpolated: the game runs at 30, and frames are added in between. Native: the game itself runs at 60 and also responds sooner (still being tested). Adaptive: native, but interpolated where a place is too heavy. Cutscenes stay at 30."
            : "60: smoother; the game runs at 30, and frames are added in between. 30: a cooler device and longer battery life. The game's speed is the same. Cutscenes stay at 30.", by -> {
            int n = Math.floorMod(rate(can) + by, names.length);
            change("in-between", n == 0 ? "no" : "yes");
            if (can) change("true-60", n == 3 ? "yes" : n == 2 ? "room" : "no");
            value(r[0], names[n]);
        });
    }
    private int rate(boolean can) {
        String t = can ? set.get("true-60") : "no";
        return t.equals("yes") ? 3 : t.equals("room") ? 2 : set.yes("in-between") ? 1 : 0;
    }

    // ---- Test Options
    private static final int CRITICAL = 0, SLOW = 2, SPOTS = 3;
    private void testing(int mark) {
        page("Test Options", "You need none of this to play. It helps Claude to find and fix faults.", () -> main(testing));
        row("Critical Moments", null, Words.of("Moments you marked with %1. They stay until you delete them here.", key("critical")), by -> critical(0));
        row("Save Report", null, Words.of("For a glitch you just saw: keeps the last ten seconds of pictures, the log, the settings and the place. While playing: %1.", key("report")),
            by -> { play.report(); dismiss(); });
        row("Slowdown Recorder", null, "Records slow places by itself while you play: on or off, what it found, and the space used.", by -> slow(0));
        row("Test Spots", null, "Short places to play for Claude, who plays the same presses again later to test new versions. Your own game waits meanwhile.", by -> spots(0));
        row("Back", null, "", by -> main(testing));
        mark(mark);
    }
    private void sure() {
        page("Quit Game?", "Unsaved progress is lost.", () -> main(testing + 1));
        row("Cancel", null, "", by -> main(testing + 1));
        row("Quit", null, "", by -> { quit = true; dismiss(); });
        mark(0);
    }

    // ---- the picture's effects (tls.cpp's Look)
    private void effects(int mark) {
        page("Visual Effects", "By default everything is as in the original game. Changes show when you go back to the game.", () -> graphics(effectsAt));
        choice("Bloom", "glow", "Bright places glow a little over their edges.", "yes", "On", "no", "Off");
        choice("Colour Grading", "colour-grading", "The game tints each place: a cold forest, a warm town. Off: plain colours.", "yes", "On", "no", "Off");
        choice("Depth of Field", "depth-blur", "In some places what is far away, or very near, is blurred.", "yes", "On", "no", "Off");
        choice("Light Shafts", "light-rays", "Rays of light in some places.", "yes", "On", "no", "Off");
        choice("Shadow Quality", "shadows", "Standard: as in the original game. High: a character's shadow shows the whole figure. A little more work.", "simple", "Standard", "detailed", "High");
        row("Reset to Default", null, "As in the original game.", by -> {
            for (String k : new String[] {"glow", "colour-grading", "depth-blur", "light-rays", "shadows"}) change(k, Settings.one(k).values[0]);
            effects(5);
        });
        row("Back", null, "", by -> graphics(effectsAt));
        mark(mark);
    }

    // ---- quick saves and critical moments, two separate lists
    private String key(String act) { return Buttons.words(table().get(act), xbox()); }
    private static String when(java.io.File f) { return Words.time(Saves.title(f)); }
    private Row entry(java.io.File f, String name, String more, Do act) {
        Row r = row(name, null, more, act);
        r.value.setText(Words.place(Saves.info(f, "place")));
        picture(r, Saves.picture(f));
        return r;
    }
    private void quick(int mark) {
        page("Quick Saves", "Choose one to go back to it or to delete it. The game's own saves stay as they are.", () -> main(QUICK));
        row("New Quick Save", null, Words.of("Keeps this moment, as %1 does while you play. The oldest of five makes room.", key("quicksave")), by -> { dismiss(); new Thread(play.saves::quickSave).start(); });
        java.util.List<java.io.File> l = play.saves.quick();
        java.io.File before = play.saves.before();
        for (int i = 0; i < l.size(); ++i) { final int me = rows.size(); java.io.File f = l.get(i); entry(f, when(f), i == 0 ? "The newest." : "", by -> load(f, () -> quick(me), () -> forget(f, me))); }
        if (before != null) { final int me = rows.size(); entry(before, Words.of("Before the last load\n%1", when(before)), "What was there when you last loaded: for a wrong press.", by -> load(before, () -> quick(me), () -> forget(before, me))); }
        if (l.size() > 1) { final int me = rows.size(); row("Delete All", null, "All quick saves in this list. Asks once more.", by -> forgetAll(l, me)); }
        if (l.isEmpty()) note("None yet.");
        row("Back", null, "", by -> main(QUICK));
        mark(mark);
    }
    private void forget(java.io.File f, int row) {
        page("Delete This Save?", Words.of("%1. This cannot be undone. The game's own saves stay as they are.", when(f)), () -> quick(row));
        row("Cancel", null, "", by -> quick(row));
        row("Delete", null, "", by -> { play.sign(play.saves.deleteQuick(java.util.List.of(f)) ? "Deleted." : "It could not be deleted."); quick(row); });
        mark(0);
    }
    private void forgetAll(java.util.List<java.io.File> l, int row) {
        page("Delete All?", Words.of("%1 quick saves. This cannot be undone. The game's own saves stay as they are.", l.size()), () -> quick(row));
        row("Cancel", null, "", by -> quick(row));
        row("Delete All", null, "", by -> { play.sign(play.saves.deleteQuick(l) ? "Deleted." : "It could not be deleted."); quick(0); });
        mark(0);
    }
    private void critical(int mark) {
        java.util.List<java.io.File> l = play.saves.critical();
        page("Critical Moments", Words.of("%1 kept. Never replaced or deleted by themselves.", l.size()), () -> testing(CRITICAL));
        for (int i = 0; i < l.size(); ++i) {
            final int me = i; java.io.File f = l.get(i);
            entry(f, GameActivity.number(f) + ".  " + when(f), Saves.info(f, "no state").isEmpty() ? "" : Words.of("A report only, it cannot be loaded: %1.", Words.told(Saves.info(f, "no state"))), by -> moment(f, me));
        }
        if (rows.isEmpty()) note(Words.of("None yet. While playing: %1.", key("critical")));
        row("Back", null, "", by -> testing(CRITICAL));
        mark(mark);
    }
    private void moment(java.io.File f, int row) {
        page(Words.of("Critical Moment %1", GameActivity.number(f)), Words.of("%1, %2, version %3. With it are kept: the pictures before it, the log, the settings and a copy of the game's own saves.", when(f), Words.place(Saves.info(f, "place")), Saves.info(f, "version")), () -> critical(row));
        row("Back", null, "", by -> critical(row));
        if (Saves.state(f).exists()) row("Load", null, "Asks once more.", by -> load(f, () -> moment(f, row), null));
        if (Saves.state(f).exists()) row("Make It a Test Spot", null, "A copy goes into the list of test spots. The moment itself stays as it is.", by -> { new Thread(() -> play.spots.fromCritical(f)).start(); critical(row); });
        row("Delete", null, "Asks once more.", by -> {
            page(Words.of("Delete moment %1?", GameActivity.number(f)), "This cannot be undone.", () -> moment(f, row));
            row("Cancel", null, "", b -> moment(f, row));
            row("Delete", null, "", b -> { play.sign(play.saves.delete(f) ? "Deleted." : "It could not be deleted."); critical(0); });
            mark(0);
        });
        mark(0);
    }
    /** forget: what its row "Delete" does; null: none here. */
    private void load(java.io.File f, Runnable goBack, Runnable forget) {
        if (GameActivity.snapInfo(Saves.state(f).getPath()).isEmpty()) {
            page("Cannot Be Loaded", "The file is damaged, or was made by a version that keeps them differently.", goBack);
            row("Back", null, "", by -> goBack.run());
            if (forget != null) row("Delete", null, "Asks once more.", by -> forget.run());
            mark(0);
            return;
        }
        page("Load This Save?", Words.of("%1. The game goes back to that moment. What is now is kept as \"Before the last load\".", when(f)), goBack);
        row("Cancel", null, "", by -> goBack.run());
        row("Load", null, "", by -> { dismiss(); new Thread(() -> play.saves.load(f)).start(); });
        if (forget != null) row("Delete", null, "Asks once more.", by -> forget.run());
        mark(0);
    }

    // ---- the controller on the touch screen (TouchPad)
    private void touch(int mark) {
        page("Touch Controls", "The icons show what a button does. ZL aims: hold it, aim with the left stick, and slide down to A to shoot.\n\nThe wheel at the top opens this menu. The eye beside it hides all the icons, and shows them again.", () -> controls(TOUCH));
        choice("Show", "touch-controller", "Auto: shown until you press a button on a controller; the eye brings them back. Always: also while you play with a controller. Off: nothing is shown, not even the eye.", "off", "Off", "auto", "Auto", "always", "Always");
        choice("Sticks", "touch-sticks", "Floating: a stick appears where your finger slides, on the left half for walking, on the right half for the camera. Fixed: both stay on the screen, in their places.", "slide", "Floating", "always", "Fixed");
        choice("Full D-Pad", "touch-dpad", "On: all four directions stay on the screen. Off: only Up, and Left and Right while you aim.", "no", "Off", "yes", "On");
        choice("Button Size", "touch-size", "The size of all buttons together. One by one: Edit Layout.", "0.85", "Small", "1", "Medium", "1.15", "Large");
        choice("Vibration", "touch-vibration", "A light tick when you press a button on the screen. Android's own setting for vibration on touch must be on too.", "no", "Off", "yes", "On");
        choice("Opacity", "touch-strength", "Low: more of the game is seen through the buttons.", "0.6", "Low", "1", "Medium", "1.4", "High");
        row("Edit Layout", null, "Drag each button to where you want it, or tap it to make it smaller or larger. With Sticks on Fixed, the sticks too.", by -> { move = true; dismiss(); });
        row("Reset Layout", null, "All buttons back to their default places and sizes.", by -> { change("touch-places", "standard"); play.sign("Layout reset to default."); });
        row("Back", null, "", by -> controls(TOUCH));
        mark(mark);
    }

    // ---- aiming by moving the device (Gyro)
    private void gyro(int mark) {
        page("Gyro Aiming", "While the crosshair is on the screen, turn and tilt the device to move it. The stick goes on working beside it. Without a crosshair nothing moves.", () -> controls(GYRO));
        choice("Gyro Aiming", "gyro", "", "no", "Off", "yes", "On");
        final String[] far = {"0", "Off", "0.5", "50%", "1", "100%", "1.5", "150%", "2", "200%", "3", "300%"};
        choice("Horizontal Sensitivity", "gyro-side", "How far the crosshair goes when you turn the device left or right. 100%: as far as you turn it.", far);
        choice("Vertical Sensitivity", "gyro-up", "How far it goes when you tilt the device up or down. 100%: as far as you tilt it.", far);
        choice("Invert Horizontal", "gyro-side-way", "On: turning the device left moves the crosshair right.", "normal", "Off", "reversed", "On");
        choice("Invert Vertical", "gyro-up-way", "On: tilting the device up moves the crosshair down.", "normal", "Off", "reversed", "On");
        row("Reset to Default", null, "", by -> {
            for (String k : new String[] {"gyro", "gyro-side", "gyro-up", "gyro-side-way", "gyro-up-way"}) change(k, Settings.one(k).values[0]);
            gyro(5);
        });
        row("Back", null, "", by -> controls(GYRO));
        mark(mark);
    }

    // ---- test spots
    private void spot() {
        page("Test Spot", "The test waits. Your own moment is kept, and your saves are not touched.", this::dismiss);
        row("Resume Test", null, "", by -> dismiss());
        row("Stop Test", null, "Back to your own moment. What was recorded so far is kept.", by -> { play.spots.stop(); dismiss(); });
        mark(0);
    }
    private void spots(int mark) {
        java.io.File left = play.spots.left();
        page("Test Spots", "Choose one and play it. Your present moment is kept first and comes back by itself; nothing is saved into your own saves.", () -> testing(SPOTS));
        if (left != null) {
            row("Return to Your Game", null, Words.of("From %1, when the game was closed during a test.", when(left)), by -> { dismiss(); play.spots.goBackTo(); });
            row("Discard That Moment", null, "Asks once more.", by -> {
                page("Discard It?", Words.of("Your moment from %1 is deleted. This cannot be undone. Your saves stay.", when(left)), () -> spots(1));
                row("Cancel", null, "", b -> spots(1));
                row("Discard", null, "", b -> { play.spots.forget(); spots(0); });
                mark(0);
            });
        } else for (java.io.File f : play.spots.all()) {
            final int me = rows.size(), n = play.spots.times(f);
            Row r = row(Spots.name(f), null, Spots.what(f) + " " + Spots.takes(f), by -> spotOne(f, me));
            r.value.setText(n == 0 ? "" : n == 1 ? Words.of("played once") : Words.of("played %1 times", n));
            picture(r, Saves.picture(f));
        }
        if (rows.isEmpty()) note("None yet. Claude puts them here. You can also make one: Critical Moments, choose one, Make It a Test Spot.");
        row("Back", null, "", by -> testing(SPOTS));
        mark(mark);
    }
    private void spotOne(java.io.File f, int row) {
        page(Spots.name(f), Words.of("%1 %2 It ends by itself, after three minutes at most. To stop sooner: \"Stop test\" on the screen, or this menu.", Spots.what(f), Spots.takes(f)), () -> spots(row));
        row("Start", null, "Counts down 3, 2, 1.", by -> { dismiss(); new Thread(() -> play.spots.start(f)).start(); });
        row("Back", null, "", by -> spots(row));
        if (Spots.yours(f) || Spots.slowPlace(f)) row("Remove from List", null, "The moment or slow place it came from stays.", by -> { play.spots.takeOff(f); spots(0); });
        mark(0);
    }

    // ---- slow places
    private void slow(int mark) {
        page("Slowdown Recorder", play.slow.where(), () -> testing(SLOW));
        choice("Record Slowdowns", "slowdown-recorder", "On: when the game gets slow, the figures, your presses, some pictures and a start moment are kept. Your own saves are never touched.", "no", "Off", "yes", "On");
        java.util.List<java.io.File> l = play.slow.all();
        for (int i = 0; i < l.size(); ++i) {
            final int me = i + 1; java.io.File f = l.get(i);
            Row r = row(when(f), null, how(f), by -> slowOne(f, me));
            r.value.setText(Words.place(Saves.info(f, "place")) + (Slow.spot(f) ? "  " + Words.of("(test spot)") : Slow.kept(f) ? "  " + Words.of("(locked)") : ""));
        }
        if (l.isEmpty()) note("None yet.");
        row("Back", null, "", by -> testing(SLOW));
        mark(mark);
    }
    /** How bad, in words. */
    private String how(java.io.File f) {
        String kind = Saves.info(f, "kind");
        if (kind.equals("crash")) return Words.of("The game ended by itself: %1.", Words.told(Saves.info(f, "why")));
        if (kind.equals("freeze")) return Words.of("The game stood still.");
        int n = play.slow.times(f);
        return Words.of("Slowest: %1 of 30. Slow for %2 s; longest frame %3 ms. %4", Saves.info(f, "worst"), Saves.info(f, "under-29"), Saves.info(f, "longest-frame"), n == 1 ? Words.of("Once here.") : Words.of("%1 times here.", n));
    }
    private void slowOne(java.io.File f, int row) {
        page(when(f), Words.of("%1, version %2, %3. %4", Words.place(Saves.info(f, "place")), Saves.info(f, "version"), Words.size(Slow.mb(Slow.size(f))), how(f)), () -> slow(row));
        row("Back", null, "", by -> slow(row));
        boolean keep = Slow.kept(f), spot = Slow.spot(f);
        if (!spot) row(keep ? "Unlock" : "Lock", null, keep ? "It may be deleted by itself when room is needed." : "It is never deleted by itself.", by -> { play.slow.keep(f, !keep); slowOne(f, row); });
        if (Saves.state(f).exists()) row(spot ? "Remove from Test Spots" : "Make It a Test Spot", null, "It is then in the list of test spots, to be played for a test, and is kept until you take it off.", by -> { play.slow.spot(f, !spot); slowOne(f, row); });
        row("Delete", null, "Asks once more.", by -> {
            page("Delete It?", "This cannot be undone. Your own saves are not touched.", () -> slowOne(f, row));
            row("Cancel", null, "", b -> slowOne(f, row));
            row("Delete", null, "", b -> { play.sign(play.slow.delete(f) ? "Deleted." : "It could not be deleted."); slow(0); });
            mark(0);
        });
        mark(0);
    }

    // ---- Button Mapping
    private boolean xbox() { return set.get("face-buttons").equals("position"); }
    private Map<String, String> table() { return Buttons.read(set.get("buttons")); }

    private void buttons(int mark) {
        waiting = null;
        page("Button Mapping", "Choose an action, then press the button for it.", () -> controls(MAPPING));
        row("Reset to Default", null, "All buttons back to their defaults.", by -> { change("buttons", Buttons.STANDARD); play.sign("Buttons reset to default."); buttons(0); });
        Map<String, String> m = table();
        for (Buttons.Act a : Buttons.ACTS) {
            StringBuilder also = new StringBuilder();
            for (Buttons.Act o : Buttons.others(m, a, m.get(a.key))) also.append(also.length() > 0 ? ", " : "").append(Words.of(o.name));
            final int me = rows.size();
            Row r = row(a.name, null, also.length() > 0 ? Words.of("Used twice: this button also does: %1.", also) : a.own ? "An action of the port, not of the game." : "", by -> ask(a, me));
            String b = Buttons.words(m.get(a.key), xbox());
            r.value.setText(also.length() > 0 ? Words.of("(twice)  %1", b) : b);
        }
        mark(mark);
    }

    private Buttons.Act waiting;                // the action whose button is waited for
    private int waitingRow;
    private final java.util.LinkedHashSet<String> pressed = new java.util.LinkedHashSet<>(), held = new java.util.LinkedHashSet<>();
    private boolean armed;                      // the press that opened the page is over
    private void ask(Buttons.Act a, int row) {
        page(a.name, a.own ? "Press the button, or hold two or three together and let go." : "Press the button.", () -> buttons(row));
        note(Words.of("Now: %1", Buttons.words(table().get(a.key), xbox())));
        row("Cancel", null, "By touch, or by Android's Back.", by -> buttons(row));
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
        for (Buttons.Act o : others) names.append(names.length() > 0 ? ", " : "").append(Words.of(o.name));
        String was = m.get(a.key);
        page("Already in Use", Words.of("%1 already does: %2.", Buttons.words(b, xbox()), names), () -> buttons(row));
        if (others.size() == 1 && (!was.contains("+") || others.get(0).own))
            row("Swap", null, Words.of("%1 then gets %2.", Words.of(others.get(0).name), Buttons.words(was, xbox())), by -> { m.put(a.key, b); m.put(others.get(0).key, was); change("buttons", Buttons.text(m)); buttons(row); });
        row("Use for Both", null, "Every press then does both.", by -> { m.put(a.key, b); change("buttons", Buttons.text(m)); buttons(row); });
        row("Cancel", null, "", by -> buttons(row));
        mark(0);
    }
    /** A combination of buttons the game uses: it sees the first one before the second is there. */
    private void gameToo(Buttons.Act a, String b, Map<String, String> m) {
        for (String x : b.split("\\+")) for (Buttons.Act o : Buttons.ACTS)
            if (!o.own && m.get(o.key).equals(x) && b.contains("+")) { play.sign("Note: pressing %1 first also does \"%2\" in the game.", Buttons.words(x, xbox()), Words.of(o.name)); return; }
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
        if (key.equals("small-display")) play.display(); else if (key.equals("bottom-screen")) play.below.look(); else if (key.startsWith("touch-")) play.touchLook(); else if (key.startsWith("gyro")) play.gyroLook(); else GameActivity.option(key, v);
    }
}
