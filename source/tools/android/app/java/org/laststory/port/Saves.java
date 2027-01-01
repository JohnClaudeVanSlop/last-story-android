package org.laststory.port;

import android.util.Log;
import java.io.File;
import java.io.FileInputStream;
import java.time.LocalDateTime;
import java.time.format.DateTimeFormatter;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * Two separate kinds of saves of the port's own, apart from the game's, which they never touch:
 *   quick/DATE-TIME/          five; a sixth takes the place of the oldest; the player can delete them in the menu
 *   critical/NNN-DATE-TIME/   moments the player marks: never replaced or deleted but by the player; each is also a report
 *   before/last/              what was there before the last load
 * In each: state.snap (the running game, snap.h), picture.jpg, info.txt. A quick one is made in "new" and renamed when it is whole.
 */
final class Saves {
    static final int SLOTS = 5;
    private static final long ROOM = 200L << 20, ROOM_CRITICAL = 500L << 20;    // so much must be free
    private static final String STATE = "state.snap";

    private final GameActivity a;
    private File making;                        // what the game's program is asked to keep, or loads
    private boolean busy;
    Saves(GameActivity a) { this.a = a; }

    private File home(String kind) { return new File(Setup.runDir(a, a.test()), kind); }
    static File state(File entry) { return new File(entry, STATE); }
    static File picture(File entry) { return new File(entry, "picture.jpg"); }

    // ---- lists, the newest first
    List<File> quick() { return list("quick", "\\d{8}-\\d{6}(-\\d+)?"); }
    List<File> critical() { return list("critical", "\\d{3,}-\\d{8}-\\d{6}"); }
    File before() { File f = new File(home("before"), "last"); return state(f).exists() ? f : null; }
    private List<File> list(String kind, String names) {
        File[] all = home(kind).listFiles((d, n) -> n.matches(names));
        List<File> l = new ArrayList<>(all == null ? List.of() : Arrays.asList(all));
        l.sort((x, y) -> y.getName().compareTo(x.getName()));
        return l;
    }
    /** One line of info.txt, or nothing. */
    static String info(File entry, String what) {
        try (FileInputStream in = new FileInputStream(new File(entry, "info.txt"))) {
            for (String l : Setup.lines(in)) if (l.startsWith(what + ": ")) return l.substring(what.length() + 2);
        } catch (Exception e) { /* none */ }
        return "";
    }
    static String title(File entry) {
        String t = info(entry, "time");
        return t.isEmpty() ? entry.getName() : t;
    }
    /** A place of the game in words that say nothing of the story. */
    static String place(String key) {
        String[] p = key.split(",");
        return p.length == 4 && p[3].length() > 3 ? "area " + p[1] + "-" + p[2] + ", part " + p[3].substring(0, p[3].length() - 3) : "no game yet";
    }
    String describe(String kind) {
        return "time: " + LocalDateTime.now().format(DateTimeFormatter.ofPattern("d MMM yyyy, HH:mm:ss", java.util.Locale.UK))
            + "\nplace: " + place(GameActivity.place())
            + "\nversion: " + a.version() + "\nkind: " + kind + "\n";
    }

    // ---- the buttons (each on a thread of its own)
    private synchronized boolean begin() {
        if (busy) { a.sign("One moment: the last one is not finished yet."); return false; }
        return busy = true;
    }
    private synchronized void end() { busy = false; making = null; }

    void quickSave() {
        if (!begin()) return;
        File dir = new File(home("quick"), "new");
        try {
            wipe(dir);
            if (!dir.mkdirs()) { a.sign("Not saved: the folder could not be made."); end(); return; }
            if (dir.getUsableSpace() < ROOM) { a.sign("Not saved: less than 200 MB free on the device."); wipe(dir); end(); return; }
            String s = describe("quick");
            Setup.write(new File(dir, "info.txt"), s);
            making = dir;
            GameActivity.onePicture(dir.getPath());
            if (!GameActivity.snapSave(state(dir).getPath(), s)) { a.sign("Not saved: one moment, please."); end(); }
        } catch (Exception e) { failed(e); }
    }
    void quickLoad() {
        List<File> l = quick();
        if (l.isEmpty()) a.sign("There is no quick save yet."); else load(l.get(0));
    }
    /** Loads any of them; what is now goes to before/last first. */
    void load(File entry) {
        if (!begin()) return;
        File dir = new File(home("before"), "new");
        try {
            wipe(dir);
            if (!dir.mkdirs() || dir.getUsableSpace() < ROOM) { a.sign("Not loaded: no room to keep the present state first."); wipe(dir); end(); return; }
            String s = describe("before the last load");
            Setup.write(new File(dir, "info.txt"), s);
            making = dir;
            GameActivity.onePicture(dir.getPath());
            a.sign("Loading…");
            if (!GameActivity.snapLoad(state(entry).getPath(), state(dir).getPath(), s)) { a.sign("Not loaded: one moment, please."); end(); }
        } catch (Exception e) { failed(e); }
    }
    /** A report and the state. Without the state it is still kept: the report holds a copy of the game's own last save. */
    void criticalMoment() {
        if (!begin()) return;
        try {
            File all = home("critical");
            all.mkdirs();
            if (all.getUsableSpace() < ROOM_CRITICAL) { a.sign("NOT kept: less than 500 MB free on the device. Make room, or delete an old one in the menu."); end(); return; }
            a.sign("Keeping this moment…");
            File dir = Report.begin(a, all, "critical moment");         // (says why, if not)
            if (dir == null) { end(); return; }
            String s = describe("critical");
            Setup.write(new File(dir, "info.txt"), s);
            making = dir;
            GameActivity.onePicture(dir.getPath());
            boolean asked = GameActivity.snapSave(state(dir).getPath(), s);
            GameActivity.pictures(dir.getPath());
            if (!asked) { noState(dir, "the program was busy"); end(); }
        } catch (Exception e) { failed(e); }
    }
    private void failed(Exception e) { Log.e("laststory", "saves", e); a.sign("Not saved: %1", e.getMessage()); end(); }
    private void noState(File dir, String why) {
        try { Setup.write(new File(dir, "info.txt"), describe("critical") + "no state: " + why + "\n"); } catch (Exception e) { Log.w("laststory", "saves: " + e); }
        a.sign("Moment %1 kept as a report only, it cannot be loaded: %2.", GameActivity.number(dir), Words.told(why));
    }

    /** The game's program has done it, or not; on one of its threads. */
    void told(String kind, String path, boolean ok, String why) {
        File dir = making;
        if (dir == null) return;
        try {
            if (kind.equals("load")) {
                if (ok) {
                    File last = new File(home("before"), "last"), old = new File(home("before"), "old");
                    wipe(old);
                    if (last.exists()) last.renameTo(old);
                    if (dir.renameTo(last)) wipe(old);
                    a.sign("Loaded. What was before is in the menu, under Quick Saves.");
                } else { wipe(dir); a.sign("Not loaded: %1.", Words.told(why)); }
            } else if (dir.getParentFile().getName().equals("critical")) {
                if (ok) a.sign("Critical moment %1 kept.", GameActivity.number(dir)); else noState(dir, why);
            } else if (ok) {
                String name = LocalDateTime.now().format(DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss"));
                File to = new File(home("quick"), name);
                for (int i = 2; to.exists(); ++i) to = new File(home("quick"), name + "-" + i);
                if (dir.renameTo(to)) {
                    List<File> l = quick();
                    for (int i = SLOTS; i < l.size(); ++i) wipe(l.get(i));      // only here, only quick ones
                    a.sign("Saved.");
                } else a.sign("Not saved: it could not be put in its place.");
            } else { wipe(dir); a.sign("Not saved: %1.", Words.told(why)); }
        } catch (Exception e) { Log.e("laststory", "saves", e); a.sign("Not saved: %1", e.getMessage()); }
        end();
    }
    /** From the menu, after the question. */
    boolean delete(File critical) { return critical().contains(critical) && wipe(critical); }
    /** The same for quick ones and the one before the last load; not while one is being made or loaded. */
    boolean deleteQuick(List<File> these) {
        if (!begin()) return false;
        boolean all = true;
        try { for (File f : these) all &= (quick().contains(f) || f.equals(before())) && wipe(f); } finally { end(); }
        return all;
    }

    private static boolean wipe(File f) {
        File[] all = f.listFiles();
        if (all != null) for (File x : all) wipe(x);
        return f.delete();
    }
}