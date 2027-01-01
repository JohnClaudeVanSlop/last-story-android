package org.laststory.port;

import android.system.Os;
import android.util.Log;
import android.view.View;
import android.view.ViewGroup;
import android.widget.RelativeLayout;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.time.LocalDateTime;
import java.time.format.DateTimeFormatter;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * Test spots: places the player plays for a test (the recording itself: spots.cpp). Nothing here writes to the player's
 * saves, quick saves or critical moments.
 *   spots/list/NAME/      a spot: state.snap, info.txt (name, what, play: seconds, heavy: slow seconds wanted), picture.jpg
 *   spots/results/DATE/   what was recorded; an empty file "fetched": Claude has it
 *   spots/own/            the player's own moment while they are in a spot; "away" is there as long as they are
 *   spots/nand/           a copy of the save folder; the game saves there in a spot; thrown away afterwards
 */
final class Spots {
    private static final long MOST = 2L << 30, ROOM = 400L << 20;
    private final GameActivity a;
    private volatile boolean running, returning, asks, offers;
    private volatile File entry, dir;
    private int tries;
    Spots(GameActivity a) { this.a = a; }

    private File home() { return new File(Setup.runDir(a, a.test()), "spots"); }
    private File own() { return new File(home(), "own"); }
    private File away() { return new File(own(), "away"); }
    private File nand() { return new File(Setup.runDir(a, a.test()), "nand"); }
    boolean running() { return running; }

    // ---- the list
    List<File> all() {
        File[] f = new File(home(), "list").listFiles((d, n) -> n.matches("[A-Za-z0-9-]{1,60}") && Saves.state(new File(d, n)).exists());
        List<File> l = new ArrayList<>(f == null ? List.of() : Arrays.asList(f));
        l.sort((x, y) -> x.getName().compareTo(y.getName()));
        for (File s : a.slow.all()) if (Slow.spot(s) && Saves.state(s).exists()) l.add(s);
        return l;
    }
    static boolean slowPlace(File e) { return e.getParentFile().getName().equals("slow"); }
    /** Its name for info.txt, and to be shown. */
    private static String plain(File e) { String n = Saves.info(e, "name"); return n.isEmpty() ? "Slow place, " + Saves.title(e) : n; }
    static String name(File e) { String n = Saves.info(e, "name"); return n.isEmpty() ? Words.of("Slow place, %1", Words.time(Saves.title(e))) : Words.told(n); }
    static String what(File e) { String w = Saves.info(e, "what"); return Words.told(w.isEmpty() ? "Play on from there, as you did before." : w); }
    private static int number(File e, String what, int usual) {
        String s = Saves.info(e, what);
        return s.matches("\\d{1,3}") ? Integer.parseInt(s) : usual;
    }
    static String takes(File e) { int s = number(e, "play", 60); return s < 90 ? Words.of("About a minute.") : Words.of("About %1 minutes.", Math.round(s / 60f)); }
    private List<File> results() {
        File[] f = new File(home(), "results").listFiles((d, n) -> n.matches("\\d{8}-\\d{6}(-\\d+)?"));
        List<File> l = new ArrayList<>(f == null ? List.of() : Arrays.asList(f));
        l.sort((x, y) -> x.getName().compareTo(y.getName()));
        return l;
    }
    int times(File e) { int n = 0; for (File r : results()) if (Saves.info(r, "spot").equals(e.getName())) ++n; return n; }
    /** The player's moment of a test that the end of the program cut short, if there is one. */
    File left() { return !running && away().exists() && Saves.state(own()).exists() ? own() : null; }

    /** A copy of a critical moment, so that the moment itself stays as it is. */
    void fromCritical(File moment) {
        File to = new File(home(), "list/moment-" + GameActivity.number(moment)), part = new File(home(), "list/_new");
        try {
            if (to.exists()) { a.sign("It is in the list already."); return; }
            wipe(part);
            if (!part.mkdirs() || part.getUsableSpace() < ROOM || !room()) { a.sign("Not made: no room."); wipe(part); return; }
            for (String n : new String[] {"state.snap", "picture.jpg"}) { File f = new File(moment, n); if (f.exists()) Files.copy(f.toPath(), new File(part, n).toPath()); }
            Setup.write(new File(part, "info.txt"), "name: Critical moment " + GameActivity.number(moment) + "\nwhat: Play on from there, as you did.\nplace: " + Saves.info(moment, "place") + "\nkind: yours\n");
            a.sign(part.renameTo(to) ? "It is in the list of test spots now. The moment itself stays." : "Not made.");
        } catch (Exception e) { Log.w("laststory", "spots: " + e); wipe(part); a.sign("Not made: %1", e.getMessage()); }
    }
    static boolean yours(File e) { return Saves.info(e, "kind").equals("yours"); }
    void takeOff(File e) { if (slowPlace(e)) a.slow.spot(e, false); else if (yours(e) && all().contains(e)) wipe(e); }

    /** At most 2 GB: the oldest results that Claude has go first. False: there is nothing that may go. */
    private boolean room() {
        for (File r : results()) { if (Slow.size(home()) < MOST) return true; if (new File(r, "fetched").exists()) wipe(r); }
        return Slow.size(home()) < MOST;
    }

    // ---- there
    /** On a thread of its own, with the menu closed. */
    void start(File e) {
        synchronized (this) { if (running || entry != null) return; entry = e; }
        try {
            if (left() != null) { quit(Words.of("your own moment of the last test is still there. See Test spots in the menu.")); return; }
            wipe(own()); wipe(new File(home(), "nand"));
            File d = new File(home(), "results/new");
            wipe(d);
            if (!d.mkdirs() || !own().mkdirs()) { quit(Words.of("the folder could not be made.")); return; }
            if (!room()) { quit(Words.of("the 2 GB for tests are full. Claude has to fetch them first.")); return; }
            if (d.getUsableSpace() < ROOM) { quit(Words.of("less than 400 MB free on the device.")); return; }
            copy(nand(), new File(home(), "nand"));
            File s = new File(Setup.home(a), "settings.txt");
            if (s.exists()) Files.copy(s.toPath(), new File(d, "settings.txt").toPath());
            String now = a.saves.describe("before a test spot");
            Setup.write(new File(own(), "info.txt"), now);
            GameActivity.onePicture(own().getPath());
            Setup.write(away(), "");
            dir = d; tries = 0;
            a.sign("Test spot: your present moment is kept first…");
            if (!GameActivity.spotStart(Saves.state(e).getPath(), Saves.state(own()).getPath(), new File(home(), "nand").getPath(), d.getPath(), now, number(e, "play", 60), number(e, "heavy", 0)))
                quit(Words.of("one moment, please."));
        } catch (Exception x) { Log.e("laststory", "spots", x); quit(x.getMessage() + "."); }
    }
    private void quit(String why) {                        // nothing has changed for the player
        a.sign(5000, "The test spot was not started: %1", why);
        if (dir != null) away().delete();
        entry = null; dir = null;
    }
    /** From the game's program: a load went well, or not. True: it was one of these. */
    boolean told(String kind, String path, boolean ok, String why) {
        if (!kind.equals("load")) return false;
        if (path.equals(Saves.state(own()).getPath())) { back(ok, why); return true; }
        File e = entry;
        if (e == null || running || !path.equals(Saves.state(e).getPath())) return false;
        if (ok) { running = true; Log.i("laststory", "spots: in " + e.getName()); }
        else { GameActivity.spotFailed(); quit(Words.told(why) + "."); }
        return true;
    }
    /** The spot is there and stands still: 3, 2, 1. */
    void count() {
        try {
            for (int i = 3; i > 0; --i) { while (a.standing()) Thread.sleep(200); big(name(entry) + "\n" + what(entry) + "\n\n" + i); Thread.sleep(1000); }
            while (a.standing()) Thread.sleep(200);
        } catch (InterruptedException e) { /* go on */ }
        big(null);
        button(true);
        GameActivity.spotGo();
    }
    void stop() { if (running) GameActivity.spotStop(); }

    // ---- and back
    void ended(String d, String facts) {
        button(false); big(null);
        File e = entry;
        Setup.write(new File(d, "info.txt"), a.saves.describe("test spot") + "spot: " + e.getName() + "\nname: " + plain(e) + "\nstate: " + Saves.state(e).getPath() + "\nrenderer: " + GameActivity.renderer() + "\n" + facts);
        a.sign(4000, "Done, thank you. Back to your own moment…");
        returning = true;
        goBack();
    }
    private void goBack() { if (!GameActivity.spotBack(Saves.state(own()).getPath(), nand().getPath())) back(false, "one moment"); }
    private void back(boolean ok, String why) {
        if (ok) {
            away().delete();
            boolean asked = returning;
            running = returning = false;
            if (asked) { asks = true; new Thread(() -> { pause(400); a.openMenu(); }).start(); }
            else { wipe(new File(home(), "nand")); a.sign(4000, "You are back at your own moment."); }
            return;
        }
        Log.w("laststory", "spots: not back yet: " + why);
        if (!returning) { a.sign(5000, "It could not be loaded: %1. It is still kept.", Words.told(why)); return; }
        if (++tries == 5) a.sign(5000, "Your own moment is kept, but cannot be loaded yet: %1. Trying on…", Words.told(why));
        new Thread(() -> { pause(1000); goBack(); }).start();   // never given up: the save folder in use is only a copy
    }
    private static void pause(int ms) { try { Thread.sleep(ms); } catch (InterruptedException e) { /* go on */ } }

    // ---- questions, in place of the pause menu when it is opened (GameActivity.menu)
    boolean wants() { return asks || offers; }
    Panel question(boolean dark, int dimAfter, int offAfter) {
        final boolean fault = asks;
        asks = offers = false;
        return new Panel(a, dark, dimAfter, offAfter) {
            {
                back = STAY;                               // it wants an answer
                if (fault) {
                    page("Done, thank you", "You are back where you were. Did you see a fault in the test?", back);
                    row("No", null, "", by -> { answer(false); dismiss(); });
                    row("Yes", null, "Something looked, sounded or moved wrong. Claude then looks at this one closely.", by -> { answer(true); dismiss(); });
                } else {
                    page("Your own moment", Words.of("The game was closed during a test spot. Your own moment from before it is kept (%1, %2).", Words.time(Saves.title(own())), Words.place(Saves.info(own(), "place"))), back);
                    row("Go back to it", null, "The game goes on from there.", by -> { dismiss(); new Thread(Spots.this::goBack).start(); });
                    row("Not now", null, "It stays kept: pause menu, Test Options, Test Spots.", by -> dismiss());
                }
                mark(0);
            }
        };
    }
    void answer(boolean fault) {
        File d = dir;
        if (d == null) return;
        try {
            File info = new File(d, "info.txt");
            StringBuilder s = new StringBuilder();
            try (FileInputStream in = new FileInputStream(info)) { for (String l : Setup.lines(in)) s.append(l).append('\n'); }
            Setup.write(info, s + "fault: " + (fault ? "yes" : "no") + "\n");
            String name = LocalDateTime.now().format(DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss"));
            Log.i("laststory", "spots: result " + name + (d.renameTo(new File(home(), "results/" + name)) ? "" : " not kept") + ", fault: " + fault);
        } catch (Exception e) { Log.e("laststory", "spots", e); }
        entry = null; dir = null;
        new Thread(() -> { wipe(own()); wipe(new File(home(), "nand")); }).start();
    }
    void goBackTo() { new Thread(this::goBack).start(); }
    void forget() { if (!running) { away().delete(); wipe(own()); } }

    // ---- the program's start
    void begin(boolean quiet) {
        wipe(new File(home(), "nand"));
        File late = new File(home(), "results/new");       // recorded whole, but the program ended before the question
        if (new File(late, "info.txt").exists()) late.renameTo(new File(home(), "results/" + LocalDateTime.now().format(DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss")))); else wipe(late);
        if (left() != null) {
            Log.i("laststory", "spots: a test was cut short, the player's moment is kept");
            if (!quiet) new Thread(() -> { for (int i = 0; i < 120 && GameActivity.stats().isEmpty(); ++i) pause(500); pause(2000); offers = true; a.openMenu(); }).start();
        }
        String t = a.test().isEmpty() ? null : Os.getenv("LASTSTORY_SPOT");           // a script's test: AT:NAME
        if (t != null && t.matches("\\d+:[A-Za-z0-9-]+")) new Thread(() -> {
            pause(1000 * Integer.parseInt(t.substring(0, t.indexOf(':'))));
            for (File e : all()) if (e.getName().equals(t.substring(t.indexOf(':') + 1))) { start(e); return; }
            Log.w("laststory", "spots: no such spot: " + t);
        }).start();
    }

    // ---- over the picture
    private GameText big, button;
    private void big(String text) {
        if (text != null) Log.i("laststory", "spots: " + text.replace('\n', '/'));
        a.runOnUiThread(() -> {
            if (!(a.over() instanceof RelativeLayout)) return;
            if (big == null) {
                big = Look.framed(a, 28, GameFont.LOGO);
                RelativeLayout.LayoutParams p = new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                p.addRule(RelativeLayout.CENTER_IN_PARENT);
                a.over().addView(big, p);
            }
            if (text != null) big.setText(text);
            big.setVisibility(text == null ? View.GONE : View.VISIBLE);
        });
    }
    private void button(boolean on) {
        a.runOnUiThread(() -> {
            if (!(a.over() instanceof RelativeLayout)) return;
            if (button == null) {
                button = Look.framed(a, 16, GameFont.CAPS);
                button.setAlpha(0.8f);
                button.setOnClickListener(v -> stop());
                RelativeLayout.LayoutParams p = new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                p.addRule(RelativeLayout.ALIGN_PARENT_TOP); p.addRule(RelativeLayout.ALIGN_PARENT_RIGHT); p.topMargin = p.rightMargin = 24;
                a.over().addView(button, p);
            }
            button.setText(Words.of("Stop test"));
            button.setVisibility(on ? View.VISIBLE : View.GONE);
        });
    }

    // ---- files
    private static void copy(File from, File to) throws IOException {
        File[] all = from.listFiles();
        if (all == null) {
            Files.copy(from.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING);
            if (to.length() != from.length()) throw new IOException(from.getName() + " was not copied whole");
            return;
        }
        if (!to.isDirectory() && !to.mkdirs()) throw new IOException("no folder " + to.getName());
        for (File f : all) if (!f.getName().equals("tmp")) copy(f, new File(to, f.getName()));
    }
    private static void wipe(File f) {
        File[] all = f.listFiles();
        if (all != null) for (File x : all) wipe(x);
        f.delete();
    }
}
