package org.laststory.port;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.os.Environment;
import android.os.Handler;
import android.os.HandlerThread;
import android.system.Os;
import android.util.Log;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.RelativeLayout;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.zip.GZIPOutputStream;

/**
 * The slowdown recorder's files (the recording itself: wiikit's slow.cpp). Apart from the player's saves, quick saves
 * and critical moments, which nothing here touches.
 *   slow/DATE-TIME/       a recording: record.txt.gz (figures, presses, log), state.snap (the start moment, if there is
 *                         one), pictures, settings.txt, info.txt; an empty file "keep": the player wants it for good,
 *                         "spot": to be a test spot
 *   slow/new/             the one under way
 *   slow/places.txt       place, how often, asked about: one line a place
 * They are made in the app's folder inside, and go to slow/ in the app's own folder on an SD card, if there is one, but
 * only while the game stands still or before it is played.
 */
final class Slow {
    static final long ROOM = 300L << 20, INSIDE = 1L << 30, CARD = 4L << 30, CARD_ROOM = 200L << 20;
    private static final String NAMES = "\\d{8}-\\d{6}(-\\d+)?";
    private final GameActivity a;
    private volatile boolean still = true;              // the game is not being played: the card may be written to
    private volatile String card = "";                  // what is wrong with it, for the menu
    private Thread mover;
    private volatile boolean again;
    private final Object files = new Object(), moving = new Object();   // one at a time: moved, or thinned out; never held by the menu
    Slow(GameActivity a) { this.a = a; }

    // ---- where
    File inside() { return new File(Setup.runDir(a, a.test()), "slow"); }
    /** The folder on the card; null: no card (or a test plays that). */
    File onCard() {
        if (test("none")) return null;
        File[] all = a.getExternalFilesDirs(null);
        for (int i = 1; all != null && i < all.length; ++i)
            if (all[i] != null && Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState(all[i])))
                return new File(a.test().isEmpty() ? all[i] : new File(all[i], "tests/" + a.test()), "slow");
        return null;
    }
    private boolean test(String what) { return !a.test().isEmpty() && what.equals(Os.getenv("LASTSTORY_CARD")); }
    private long most(long usual) {                      // a test's own small limit, in MB
        String t = a.test().isEmpty() ? null : Os.getenv("LASTSTORY_SLOWMOST");
        return t != null && t.matches("\\d{1,5}") ? Long.parseLong(t) << 20 : usual;
    }

    private static List<File> list(File in) {
        File[] all = in == null ? null : in.listFiles((d, n) -> n.matches(NAMES));
        return new ArrayList<>(all == null ? List.of() : Arrays.asList(all));
    }
    /** All of them, the newest first. */
    List<File> all() {
        List<File> l = list(inside());
        for (File f : list(onCard())) if (!new File(inside(), f.getName()).exists()) l.add(f);
        l.sort((x, y) -> y.getName().compareTo(x.getName()));
        return l;
    }
    static boolean kept(File e) { return new File(e, "keep").exists() || new File(e, "spot").exists(); }
    static boolean spot(File e) { return new File(e, "spot").exists(); }
    static long size(File f) {
        File[] all = f.listFiles();
        if (all == null) return f.length();
        long n = 0;
        for (File x : all) n += size(x);
        return n;
    }
    private static long sizes(List<File> l) { long n = 0; for (File f : l) n += size(f); return n; }
    private static void wipe(File f) {
        File[] all = f.listFiles();
        if (all != null) for (File x : all) wipe(x);
        f.delete();
    }
    private static double number(File e, String what) {
        try { return Double.parseDouble(Saves.info(e, what)); } catch (Exception x) { return 0; }
    }
    /** How bad: the frames that were missing, and a tenth of a second counts as one. */
    static double bad(File e) { return number(e, "missing") + number(e, "longest-frame") / 100; }
    static boolean ended(File e) { String k = Saves.info(e, "kind"); return k.startsWith("crash") || k.startsWith("freeze"); }

    /** For the menu: the space used, and the card. */
    String where() {
        File c = onCard();
        String in = Words.size(mb(sizes(list(inside()))));
        if (c == null) return Words.of("Inside: %1 of 1 GB. No SD card: they stay inside.", in);
        return Words.of("Inside: %1 of 1 GB. On the SD card: %2 of 4 GB. %3", in, Words.size(mb(sizes(list(c)))), Words.of(card)).trim();
    }
    static String mb(long n) { return n < (1L << 20) / 2 ? "0 MB" : (n + (1L << 19) >> 20) + " MB"; }

    // ---- places: how often, and whether the question was put
    private static final class Place { int times; boolean asked; }
    private synchronized Map<String, Place> places() {
        Map<String, Place> m = new TreeMap<>();
        try (FileInputStream in = new FileInputStream(new File(inside(), "places.txt"))) {
            for (String l : Setup.lines(in)) {
                String[] p = l.split("\t");
                if (p.length < 3 || !p[1].matches("\\d{1,6}")) continue;
                Place x = new Place(); x.times = Integer.parseInt(p[1]); x.asked = p[2].equals("asked");
                m.put(p[0], x);
            }
        } catch (IOException e) { /* none yet */ }
        return m;
    }
    private synchronized void change(String key, boolean once, boolean asked) {
        Map<String, Place> m = places();
        Place p = m.computeIfAbsent(key, k -> new Place());
        if (once) ++p.times;
        p.asked |= asked;
        StringBuilder s = new StringBuilder();
        for (Map.Entry<String, Place> e : m.entrySet()) s.append(e.getKey()).append('\t').append(e.getValue().times).append('\t').append(e.getValue().asked ? "asked" : "-").append('\n');
        File f = new File(inside(), "places.txt"), n = new File(inside(), "places.new");
        Setup.write(n, s.toString());
        n.renameTo(f);
    }
    int times(File e) { Place p = places().get(Saves.info(e, "place-key")); return p == null ? 1 : Math.max(1, p.times); }

    // ---- a recording, on the recorder's own thread
    private volatile File now;
    String begin(String why) {
        File dir = new File(inside(), "new");
        inside().mkdirs();
        if (inside().getUsableSpace() < ROOM) return "";
        wipe(dir);
        if (!dir.mkdir()) return "";
        try { Report.copy(a.settings().file(), new File(dir, "settings.txt"), 1 << 20); } catch (Exception e) { Log.w("laststory", "slow: " + e); }
        Setup.write(new File(dir, "info.txt"), a.saves.describe("slow place"));
        now = dir;
        return dir.getPath();
    }
    void end(String path, String facts) {
        File dir = new File(path);
        String kind = facts.contains("ended: the game stood still") ? "freeze" : "slow place";
        String old = Saves.info(dir, "time"), place = Saves.info(dir, "place");
        Setup.write(new File(dir, "info.txt"), "time: " + old + "\nplace: " + place + "\nversion: " + a.version() + "\nkind: " + kind + "\n" + facts);
        File to = whole(dir);
        now = null;
        if (to == null) return;
        Log.i("laststory", "slow: kept " + to.getName() + ", " + mb(size(to)) + ": " + Saves.info(to, "why") + ", worst " + Saves.info(to, "worst"));
        thin(false);
        if (still) still(true);
    }
    /** Packed, named, counted. */
    private File whole(File dir) {
        File text = new File(dir, "record.txt"), packed = new File(dir, "record.txt.gz");
        try (FileInputStream in = new FileInputStream(text); GZIPOutputStream out = new GZIPOutputStream(new FileOutputStream(packed))) {
            in.transferTo(out);
            out.finish();
            text.delete();
        } catch (IOException e) { packed.delete(); Log.w("laststory", "slow: not packed: " + e); }
        String name = java.time.LocalDateTime.now().format(java.time.format.DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss"));
        File to = new File(inside(), name);
        for (int i = 2; to.exists(); ++i) to = new File(inside(), name + "-" + i);
        if (!dir.renameTo(to)) return null;
        change(Saves.info(to, "place-key"), true, false);
        return to;
    }
    /** Two of a place, the worst; then the oldest go until the limits hold. What the player keeps never goes. On the card only while the game stands still. */
    private void thin(boolean cardToo) { synchronized (files) { thinned(cardToo); } }
    private void thinned(boolean cardToo) {
        Map<String, List<File>> by = new TreeMap<>();
        for (File e : all()) if (!kept(e) && !ended(e)) by.computeIfAbsent(Saves.info(e, "place-key"), k -> new ArrayList<>()).add(e);
        for (List<File> l : by.values()) {
            l.sort((x, y) -> Double.compare(bad(y), bad(x)));
            for (int i = 2; i < l.size(); ++i) if (cardToo || l.get(i).getParentFile().equals(inside())) wipe(l.get(i));
        }
        limit(inside(), most(INSIDE));
        if (cardToo) { File c = onCard(); if (c != null) limit(c, most(CARD)); }
    }
    private void limit(File in, long most) {
        List<File> l = list(in);
        l.sort((x, y) -> x.getName().compareTo(y.getName()));
        long n = sizes(l);
        for (File e : l) { if (n <= most) return; if (kept(e)) continue; n -= size(e); wipe(e); Log.i("laststory", "slow: the oldest went: " + e.getName()); }
    }

    // ---- to the card
    /** The game stands still, or goes on: then nothing more is written to the card. */
    void still(boolean on) {
        still = on;
        if (!on) return;
        synchronized (moving) {
            again = true;
            if (mover != null && mover.isAlive()) return;
            mover = new Thread(() -> { while (again) { again = false; move(); } });
            mover.setPriority(Thread.MIN_PRIORITY);
            mover.start();
        }
    }
    /** Played again; before the first place nobody plays yet. */
    void goesOn() {
        try { if (!GameActivity.place().isEmpty()) still = false; } catch (UnsatisfiedLinkError e) { /* the program is not loaded */ }
    }
    private static final class GoesOn extends IOException { }
    private void move() {
        try {
            File to = onCard();
            card = "";
            if (to != null) {
                to.mkdirs();
                File[] parts = to.listFiles((d, n) -> n.startsWith("part-"));      // of a move that was cut short
                if (parts != null) for (File f : parts) wipe(f);
                List<File> l = list(inside());
                l.sort((x, y) -> x.getName().compareTo(y.getName()));
                for (File e : l) {
                    if (!still) return;
                    synchronized (files) {
                    if (!e.exists()) continue;           // thinned out, or deleted in the menu
                    long n = size(e);
                    if (test("full") || to.getUsableSpace() < n + CARD_ROOM) { card = "The card is full: new ones stay inside."; break; }
                    File part = new File(to, "part-" + e.getName()), end = new File(to, e.getName());
                    try {
                        if (!part.mkdir()) throw new IOException("the folder could not be made");
                        for (File f : e.listFiles()) if (!copied(f, new File(part, f.getName()))) throw new IOException(f.getName() + " is not the same on the card");
                        if (!part.renameTo(end)) throw new IOException("not renamed");
                        wipe(e);
                        Log.i("laststory", "slow: " + e.getName() + " is on the card, " + mb(n));
                    } catch (GoesOn g) {
                        return;                         // the part goes the next time: nothing is written now
                    } catch (IOException x) {
                        card = "The card could not be written: new ones stay inside.";
                        Log.w("laststory", "slow: card: " + x);
                        wipe(part);
                        break;
                    }
                    }
                }
            }
            if (still) thin(true);
        } catch (Exception e) {                          // a card pulled out must never stop anything
            card = "The card could not be used: new ones stay inside.";
            Log.w("laststory", "slow: move: " + e);
        }
    }
    /** Copied, on the card for certain, read back and compared. */
    private boolean copied(File from, File to) throws IOException {
        byte[] b = new byte[1 << 17];
        try {
            MessageDigest one = MessageDigest.getInstance("SHA-256"), two = MessageDigest.getInstance("SHA-256");
            try (FileInputStream in = new FileInputStream(from); FileOutputStream out = new FileOutputStream(to)) {
                for (int n; (n = in.read(b)) > 0;) { if (!still) throw new GoesOn(); out.write(b, 0, n); one.update(b, 0, n); }
                out.getFD().sync();
            }
            try (FileInputStream in = new FileInputStream(to)) {
                for (int n; (n = in.read(b)) > 0;) { if (!still) throw new GoesOn(); two.update(b, 0, n); }
            }
            return Arrays.equals(one.digest(), two.digest());
        } catch (java.security.NoSuchAlgorithmException e) { throw new IOException(e); }
    }

    // ---- the menu's
    void keep(File e, boolean on) { mark(e, "keep", on); }
    void spot(File e, boolean on) { mark(e, "spot", on); }
    private void mark(File e, String what, boolean on) {
        File f = new File(e, what);
        if (on) Setup.write(f, ""); else f.delete();
    }
    boolean delete(File e) { if (!all().contains(e)) return false; wipe(e); return !e.exists(); }

    // ---- "very slow": a question by touch only, so that no button is taken from the game
    private LinearLayout box;
    private long asked = -600_000;
    private final Runnable no = () -> close("no answer");
    void bad() {
        String key = GameActivity.place();
        Place p = places().get(key);
        if (android.os.SystemClock.elapsedRealtime() - asked < 600_000 || p != null && p.asked) return;
        asked = android.os.SystemClock.elapsedRealtime();
        change(key, false, true);
        a.runOnUiThread(() -> {
            if (box != null) return;
            ViewGroup over = a.over();
            if (!(over instanceof RelativeLayout)) return;
            box = new LinearLayout(a);
            box.setOrientation(LinearLayout.HORIZONTAL); box.setGravity(Gravity.CENTER_VERTICAL);
            float dp = a.getResources().getDisplayMetrics().density;
            box.setBackground(Look.parchment(dp)); box.setPadding(Math.round(24 * dp), Math.round(10 * dp), Math.round(16 * dp), Math.round(10 * dp));
            word("This place is very slow. Stop here and keep it?", null);
            word("Yes", () -> { close("yes"); keepNow(); });
            word("No", () -> close("no"));
            RelativeLayout.LayoutParams l = new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            l.addRule(RelativeLayout.ALIGN_PARENT_TOP); l.addRule(RelativeLayout.CENTER_HORIZONTAL); l.topMargin = 30;
            over.addView(box, l);
            box.postDelayed(no, 8000);
            box.post(() -> { if (box != null) { int[] at = new int[2]; android.view.View y = box.getChildAt(1); y.getLocationOnScreen(at); Log.e("laststory", "slow: asked; yes is at " + (at[0] + y.getWidth() / 2) + " " + (at[1] + y.getHeight() / 2)); } });
        });
    }
    private void word(String s, Runnable tapped) {
        float dp = a.getResources().getDisplayMetrics().density;
        GameText t = tapped == null ? new GameText(a, 16, Look.INK, GameFont.PLAINLY).plain() : new GameText(a, 18, Look.INK, GameFont.CAPS).lit(true);
        t.setText(Words.of(s));
        if (tapped != null) {
            t.setBackground(Look.bar(dp)); t.setPadding(Math.round(18 * dp), Math.round(8 * dp), Math.round(18 * dp), Math.round(8 * dp));
            t.setOnClickListener(v -> tapped.run());
            LinearLayout.LayoutParams l = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            l.leftMargin = Math.round(10 * dp);
            box.addView(t, l);
        } else box.addView(t);
        t.setFocusableInTouchMode(false);
    }
    private void close(String why) {
        if (box == null) return;
        box.removeCallbacks(no);
        ((ViewGroup) box.getParent()).removeView(box);
        box = null;
        Log.i("laststory", "slow: asked, " + why);
    }
    private void keepNow() {
        File f = now;
        if (f == null) { List<File> l = all(); if (!l.isEmpty()) f = l.get(0); }
        if (f != null) keep(f, true);
        a.openMenu();
    }

    // ---- the start
    private static File ringDir(android.content.Context c, String test) { return new File(c.getFilesDir(), test.isEmpty() ? "slow" : "slow-test"); }
    /** Before the game's program is loaded: the last run's ring is put aside. */
    static void prepare(android.content.Context c, String test, boolean on) {
        File dir = ringDir(c, test), ring = new File(dir, "ring.bin"), last = new File(dir, "ring-last.bin");
        dir.mkdirs();
        last.delete();
        if (ring.exists()) ring.renameTo(last);
        Settings.env("WIIKIT_SLOW", dir.getPath());
        if (!on) Settings.env("WIIKIT_SLOWOFF", "1");
    }
    private HandlerThread heat;
    void start() {
        new Thread(() -> {
            try { crashed(); } catch (Exception e) { Log.w("laststory", "slow: the last run: " + e); }
            still(true);
            for (int i = 0; i < 1200 && still; ++i) {          // until the game is in a place: before that nobody plays
                android.os.SystemClock.sleep(250);
                if (!GameActivity.place().isEmpty()) { still = a.standing(); break; }
            }
            if (!a.standing()) still = false;
        }).start();
        heat = new HandlerThread("heat"); heat.start();
        Handler h = new Handler(heat.getLooper());
        h.postDelayed(new Runnable() { @Override public void run() { heat(); h.postDelayed(this, 5000); } }, 3000);
    }
    private void heat() {
        if (a.standing()) return;
        android.content.Intent b = a.registerReceiver(null, new android.content.IntentFilter(android.content.Intent.ACTION_BATTERY_CHANGED));
        android.os.PowerManager p = a.getSystemService(android.os.PowerManager.class);
        GameActivity.slowNote("heat: battery " + (b == null ? -1 : b.getIntExtra("temperature", -10) / 10.0) + " C, " + (b == null ? -1 : b.getIntExtra("level", -1)) + " %, thermal status "
            + (p == null ? -1 : p.getCurrentThermalStatus()) + ", headroom " + (p == null ? -1 : p.getThermalHeadroom(0)));
    }

    /** Did the last run end badly? Then what the ring still holds is kept, with the start moment of a recording that was under way. */
    private void crashed() throws Exception {
        File last = new File(ringDir(a, a.test()), "ring-last.bin"), half = new File(inside(), "new");
        byte[] all = null;
        if (last.exists() && last.length() < 8 << 20) try (FileInputStream in = new FileInputStream(last)) { all = in.readAllBytes(); }
        String how = "";
        ApplicationExitInfo x = null;
        if (all != null && all.length > 64 && new String(all, 0, 7, StandardCharsets.US_ASCII).equals("WKRING1")) {
            ByteBuffer b = ByteBuffer.wrap(all).order(ByteOrder.LITTLE_ENDIAN);
            long written = b.getLong(16), size = b.getLong(24), epoch = b.getLong(32);
            List<ApplicationExitInfo> l = a.getSystemService(ActivityManager.class).getHistoricalProcessExitReasons(null, 0, 1);
            if (b.getInt(8) == 1 && written > 0 && size + 64 == all.length && !l.isEmpty() && l.get(0).getTimestamp() / 1000 >= epoch - 5) {
                x = l.get(0);
                switch (x.getReason()) {
                    case ApplicationExitInfo.REASON_CRASH: how = "the app failed"; break;
                    case ApplicationExitInfo.REASON_CRASH_NATIVE: how = "the game's program crashed"; break;
                    case ApplicationExitInfo.REASON_ANR: how = "the app did not answer"; break;
                    case ApplicationExitInfo.REASON_SIGNALED: how = "ended by signal " + x.getStatus(); break;
                    case ApplicationExitInfo.REASON_LOW_MEMORY: if (x.getImportance() <= ActivityManager.RunningAppProcessInfo.IMPORTANCE_VISIBLE) how = "Android needed the memory"; break;
                    case ApplicationExitInfo.REASON_EXIT_SELF: if (x.getStatus() != 0) how = "the game ended itself with " + x.getStatus(); break;
                    default: break;
                }
            }
            if (!how.isEmpty()) {
                inside().mkdirs();
                if (inside().getUsableSpace() < ROOM || !half.exists() && !half.mkdir()) return;
                int from = written > size ? (int) (written % size) : 0, n = (int) Math.min(written, size);
                byte[] text = new byte[n];
                for (int i = 0; i < n; ++i) text[i] = all[64 + (int) ((from + (long) i) % size)];
                try (FileOutputStream out = new FileOutputStream(new File(half, "record.txt"))) { out.write(text); }
                Report.copy(new File(Setup.runDir(a, a.test()), "log-previous.txt"), new File(half, "log.txt"), 1 << 20);
                try (InputStream in = x.getTraceInputStream()) { if (in != null) try (FileOutputStream out = new FileOutputStream(new File(half, "trace.bin"))) { in.transferTo(out); } }
                String key = "", s = new String(text, StandardCharsets.UTF_8);
                java.util.regex.Matcher m = java.util.regex.Pattern.compile("place: (\\d+,\\d+,\\d+,\\d+)").matcher(s);
                while (m.find()) key = m.group(1);
                Setup.write(new File(half, "info.txt"), "time: " + java.time.LocalDateTime.ofInstant(java.time.Instant.ofEpochMilli(x.getTimestamp()), java.time.ZoneId.systemDefault())
                        .format(java.time.format.DateTimeFormatter.ofPattern("d MMM yyyy, HH:mm:ss", java.util.Locale.UK))
                    + "\nplace: " + Saves.place(key) + "\nversion: " + a.version() + "\nkind: crash\nwhy: " + how + "\nplace-key: " + key + "\nstart-moment: " + (Saves.state(half).exists() ? "yes" : "no") + "\n");
                File to = whole(half);
                Log.e("laststory", "slow: the last run: " + how + "; kept as " + (to == null ? "?" : to.getName()));
            }
        }
        last.delete();
        if (how.isEmpty() && half.exists() && now == null) wipe(half);
    }
}
