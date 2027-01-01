package org.laststory.port;

import android.content.Context;
import android.os.Environment;
import android.os.StatFs;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Where the game's files (game/, 5 GB) lie: in the app's folder on the device, or in its folder on the SD card. Everything else
 * (saves, settings, the program built here) always stays on the device. The setting game-files is what the player wants;
 * game-at.txt in the app's folder is where they really are (the card's folder; no such file: the device). At a start with the
 * two different, the start page moves them: all are copied first, then the new place counts, and only then the old ones go.
 */
final class Card {
    interface Said { void done(long bytes, long of); }
    private static final String AT = "game-at.txt", LEFT = "game-left.txt", LIST = "game-files.txt";
    /** What the game's files take, and what the building takes on the device beside them. */
    static final long GAME = 5300000000L, BUILD = 1700000000L;
    /** What a file takes besides its bytes, in bytes, for the percentage: most of the 12,900 are tiny, and a card takes only some dozens of them a second. */
    private static final long EACH = 400000;

    /** The app's folder on the card that is in the device; null: none. The one with the game on it, if there are several. */
    static File folder(Context c) {
        File[] all = c.getExternalFilesDirs(null);
        String at = line(new File(Setup.home(c), AT));
        File first = null;
        for (int i = 1; all != null && i < all.length; ++i) {
            if (all[i] == null || !Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState(all[i]))) continue;
            if (all[i].getPath().equals(at)) return all[i];
            if (first == null) first = all[i];
        }
        return first;
    }
    static boolean on(Context c) { return !line(new File(Setup.home(c), AT)).isEmpty(); }
    /** The folder with game/ in it, also if that card is not in the device. */
    static File place(Context c) { String at = line(new File(Setup.home(c), AT)); return at.isEmpty() ? Setup.home(c) : new File(at); }
    /** The game is on a card, and that card is not in the device. */
    static boolean out(Context c) { File f; return on(c) && ((f = folder(c)) == null || !f.equals(place(c))); }
    /** From now on they are there (null: on the device). Nothing is moved. */
    static void now(Context c, File card) {
        File at = new File(Setup.home(c), AT);
        if (card == null) at.delete(); else Setup.write(at, card.getPath() + "\n");
    }
    static boolean begun(Context c) { return new File(place(c), LIST).exists(); }
    static long free(File f) { try { return new StatFs(f.getPath()).getAvailableBytes(); } catch (IllegalArgumentException e) { return 0; } }

    private static String line(File f) {
        if (!f.exists()) return "";
        try { List<String> l = Setup.lines(new FileInputStream(f)); return l.isEmpty() ? "" : l.get(0).trim(); }
        catch (IOException e) { android.util.Log.w("laststory", "card: " + e); return ""; }
    }

    /** The game's files to the card or back. What is there already in its full size is not copied again: broken off, it goes on where it was. */
    static void move(Context c, boolean toCard, Said said) throws Exception {
        final File home = Setup.home(c), from = place(c), to = toCard ? folder(c) : home;
        if (to == null) throw new IOException("There is no SD card in the device.");
        if (from.equals(to)) return;
        final List<String> names = new ArrayList<>();
        final List<Long> sizes = new ArrayList<>();
        long all = 0, had = 0;
        for (String l : Setup.list(c)) {
            int tab = l.indexOf('\t');
            if (tab < 0 || !l.startsWith("game/", tab + 1)) continue;
            String name = l.substring(tab + 1);
            long size = Long.parseLong(l.substring(0, tab));
            if (Arrays.asList(name.split("/")).contains("..")) throw new IOException("a wrong name in the list: " + name);
            names.add(name); sizes.add(size); all += size;
            if (new File(to, name).length() == size) had += size;
        }
        if (names.isEmpty()) throw new IOException("The list of the game's files is missing.");
        if (free(to) < all - had + 200000000L) throw new IOException("There is not enough room: " + (all - had + 200000000L) / 100000000L / 10.0 + " GB are needed, and " + free(to) / 100000000L / 10.0 + " GB are free.");
        final long sum = all + names.size() * EACH;
        final AtomicLong done = new AtomicLong();
        final int at = 6;                                                     // thousands of small files: a card takes several at once better
        ExecutorService pool = Executors.newFixedThreadPool(at);
        List<Future<?>> each = new ArrayList<>();
        try {
            for (int i = 0; i < names.size(); ++i) {
                final File a = new File(from, names.get(i)), b = new File(to, names.get(i));
                final long size = sizes.get(i);
                each.add(pool.submit(() -> { if (!arrived(a, b, size)) copy(a, b, size); said.done(done.addAndGet(size + EACH), sum); return null; }));
            }
            for (Future<?> f : each) f.get();
        } catch (ExecutionException e) { throw e.getCause() instanceof Exception ? (Exception) e.getCause() : e; }
        finally { pool.shutdownNow(); }
        File list = new File(from, LIST);
        if (list.exists()) copy(list, new File(to, LIST), list.length());
        File used = new File(from, "shaderlist.txt");                          // the game's program writes it beside game/
        if (used.exists() && toCard) copy(used, new File(to, used.getName()), used.length());
        try { new ProcessBuilder("sync").start().waitFor(); } catch (IOException e) { android.util.Log.w("laststory", "card: " + e); }
        for (int i = 0; i < names.size(); ++i) if (new File(to, names.get(i)).length() != sizes.get(i)) throw new IOException("This file did not arrive whole: " + names.get(i));
        Setup.write(new File(home, LEFT), from.getPath() + "\n");
        now(c, toCard ? to : null);
        if (on(c) != toCard) throw new IOException("The new place could not be written down.");
        tidy(c);
    }
    /** Copied by an earlier try. A small one is compared: copy() does not wait for it, and a card pulled out may keep its size without what is in it. */
    private static boolean arrived(File a, File b, long size) throws IOException {
        if (!b.exists() || b.length() != size) return false;
        return size > 1 << 20 || Arrays.equals(java.nio.file.Files.readAllBytes(a.toPath()), java.nio.file.Files.readAllBytes(b.toPath()));
    }
    private static void copy(File a, File b, long size) throws IOException {
        b.getParentFile().mkdirs();
        final boolean small = size <= 1 << 20;                                  // at once under its name: renaming is what takes a card longest (arrived() looks into it)
        File part = small ? b : new File(b.getPath() + ".part");
        try (FileInputStream in = new FileInputStream(a); FileOutputStream out = new FileOutputStream(part)) {
            byte[] x = new byte[1 << 18];
            long n = 0;
            for (int k; (k = in.read(x)) > 0; n += k) {
                if (Thread.currentThread().isInterrupted()) throw new IOException("broken off");
                out.write(x, 0, k);
            }
            if (n != size) throw new IOException("This file is not whole: " + a.getName());
            if (!small) out.getFD().sync();
        }
        if (!small && !part.renameTo(b)) throw new IOException("This file could not be kept: " + b.getName());
    }

    /** The old place's files after a move, also of one that was broken off in the middle of this: only those of the game's own list. */
    static void tidy(Context c) {
        File home = Setup.home(c), left = new File(home, LEFT);
        String old = line(left);
        if (old.isEmpty()) return;
        File from = new File(old), now = place(c);
        if (from.equals(now) || out(c) || !(from.equals(home) || from.isDirectory())) { if (from.equals(now)) left.delete(); return; }
        try {
            java.util.TreeSet<String> folders = new java.util.TreeSet<>(java.util.Comparator.comparing(String::length).reversed().thenComparing(s -> s));
            for (String l : Setup.list(c)) {
                int tab = l.indexOf('\t');
                if (tab < 0 || !l.startsWith("game/", tab + 1)) continue;
                String name = l.substring(tab + 1);
                File f = new File(from, name), here = new File(now, name);
                if (here.length() != Long.parseLong(l.substring(0, tab))) { android.util.Log.w("laststory", "card: kept, as the new one is not whole: " + name); return; }
                f.delete();
                for (int k = name.lastIndexOf('/'); k > 0; k = name.lastIndexOf('/', k - 1)) folders.add(name.substring(0, k));
            }
            for (String s : folders) new File(from, s).delete();             // (only an empty folder goes)
            if (new File(now, LIST).exists()) new File(from, LIST).delete();
            left.delete();
        } catch (IOException | NumberFormatException e) { android.util.Log.w("laststory", "card: " + e); }
    }

    private Card() {}
}
